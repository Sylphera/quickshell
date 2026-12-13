// Minimal org.freedesktop.login1 (logind) service for Riceport on Windows.
// Launches a private loopback dbus-daemon, registers org.freedesktop.login1
// on it, writes the bus address to <root>/run/dbus/system_bus_address, and
// maps logind Manager/Session calls and Windows power broadcasts cleanly.

#include <windows.h>
#include <powrprof.h>

#include <cstdio>
#include <string>

#include <qcoreapplication.h>
#include <qdbusabstractadaptor.h>
#include <qdbusconnection.h>
#include <qdbuserror.h>
#include <qdbusextratypes.h>
#include <qdir.h>
#include <qfile.h>
#include <qfileinfo.h>
#include <qlockfile.h>
#include <qobject.h>
#include <qsavefile.h>
#include <qstring.h>
#include <qtimer.h>

using namespace Qt::StringLiterals;

namespace {

constexpr const char* kSessionPath = "/org/freedesktop/login1/session/self";

QString riceportRoot() {
	auto root = qEnvironmentVariable("RICEPORT_ROOT");
	if (!root.isEmpty()) return QDir::cleanPath(root);
	auto local = qEnvironmentVariable("LOCALAPPDATA");
	if (!local.isEmpty()) return QDir::cleanPath(local + u"/Riceport/root"_s);
	return QDir::cleanPath(QCoreApplication::applicationDirPath() + u"/../root"_s);
}

bool ensureBusConfig(const QString& confPath) {
	if (QFileInfo::exists(confPath)) return true;
	QDir().mkpath(QFileInfo(confPath).absolutePath());
	QSaveFile file(confPath);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) return false;
	constexpr const char* kXml =
	    "<!DOCTYPE busconfig PUBLIC \"-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN\"\n"
	    " \"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd\">\n"
	    "<busconfig>\n"
	    "  <type>system</type>\n"
	    "  <listen>nonce-tcp:host=127.0.0.1,port=0</listen>\n"
	    "  <auth>EXTERNAL</auth>\n"
	    "  <auth>DBUS_COOKIE_SHA1</auth>\n"
	    "  <auth>ANONYMOUS</auth>\n"
	    "  <allow_anonymous/>\n"
	    "  <policy context=\"default\">\n"
	    "    <allow send_destination=\"*\" eavesdrop=\"true\"/>\n"
	    "    <allow eavesdrop=\"true\"/>\n"
	    "    <allow own=\"*\"/>\n"
	    "  </policy>\n"
	    "</busconfig>\n";
	file.write(kXml);
	return file.commit();
}

bool enableShutdownPrivilege() {
	HANDLE token = nullptr;
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) return false;
	TOKEN_PRIVILEGES priv {};
	priv.PrivilegeCount = 1;
	priv.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
	const bool ok = LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME, &priv.Privileges[0].Luid)
	             && AdjustTokenPrivileges(token, FALSE, &priv, 0, nullptr, nullptr)
	             && GetLastError() == ERROR_SUCCESS;
	CloseHandle(token);
	return ok;
}

void doExitWindows(UINT flags) {
	if (flags != EWX_LOGOFF) enableShutdownPrivilege();
	ExitWindowsEx(flags, SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_MINOR_OTHER | SHTDN_REASON_FLAG_PLANNED);
}

struct BusDaemon {
	HANDLE job = nullptr;
	HANDLE process = nullptr;
	QString address;

	~BusDaemon() {
		if (this->process) CloseHandle(this->process);
		if (this->job) CloseHandle(this->job);
	}

	bool start(const QString& root, const QString& confPath) {
		const auto exe = QDir::toNativeSeparators(root + u"/ucrt64/bin/dbus-daemon.exe"_s);
		if (!QFileInfo::exists(exe)) return false;

		this->job = CreateJobObjectW(nullptr, nullptr);
		if (this->job) {
			JOBOBJECT_EXTENDED_LIMIT_INFORMATION info {};
			info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
			SetInformationJobObject(this->job, JobObjectExtendedLimitInformation, &info, sizeof(info));
		}

		SECURITY_ATTRIBUTES sa {};
		sa.nLength = sizeof(sa);
		sa.bInheritHandle = TRUE;
		HANDLE readPipe = nullptr;
		HANDLE writePipe = nullptr;
		if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) return false;
		SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

		const auto confNative = QDir::toNativeSeparators(confPath);
		std::wstring cmd = L"\"" + exe.toStdWString() + L"\" --config-file=\"" + confNative.toStdWString()
		                 + L"\" --print-address=1";

		STARTUPINFOW si {};
		si.cb = sizeof(si);
		si.dwFlags = STARTF_USESTDHANDLES;
		si.hStdOutput = writePipe;
		si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
		si.hStdInput = INVALID_HANDLE_VALUE;

		PROCESS_INFORMATION pi {};
		const BOOL created = CreateProcessW(
		    nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
		    nullptr, nullptr, &si, &pi
		);
		CloseHandle(writePipe);
		if (!created) {
			CloseHandle(readPipe);
			return false;
		}
		if (this->job) AssignProcessToJobObject(this->job, pi.hProcess);
		ResumeThread(pi.hThread);
		CloseHandle(pi.hThread);
		this->process = pi.hProcess;

		std::string line;
		char buf[512];
		DWORD bytesRead = 0;
		while (ReadFile(readPipe, buf, sizeof(buf), &bytesRead, nullptr) && bytesRead > 0) {
			line.append(buf, bytesRead);
			if (const auto nl = line.find('\n'); nl != std::string::npos) {
				line.resize(nl);
				break;
			}
		}
		CloseHandle(readPipe);
		while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
		this->address = QString::fromUtf8(line.data(), static_cast<qsizetype>(line.size()));
		return !this->address.isEmpty();
	}

	bool alive() const {
		return this->process && WaitForSingleObject(this->process, 0) == WAIT_TIMEOUT;
	}
};

} // namespace

class SessionObject final: public QObject {
	Q_OBJECT

public:
	explicit SessionObject(QObject* parent = nullptr): QObject(parent) {}

	void emitLock() { emit lockRequested(); }
	void emitUnlock() { emit unlockRequested(); }

signals:
	void lockRequested();
	void unlockRequested();
};

class SessionAdaptor final: public QDBusAbstractAdaptor {
	Q_OBJECT
	Q_CLASSINFO("D-Bus Interface", "org.freedesktop.login1.Session")

public:
	explicit SessionAdaptor(SessionObject* session): QDBusAbstractAdaptor(session), session(session) {
		QObject::connect(session, &SessionObject::lockRequested, this, &SessionAdaptor::Lock);
		QObject::connect(session, &SessionObject::unlockRequested, this, &SessionAdaptor::Unlock);
	}

public slots:
	void Terminate() {
		QTimer::singleShot(50, [] { doExitWindows(EWX_LOGOFF); });
	}

signals:
	void Lock();
	void Unlock();

private:
	SessionObject* session;
};

class ManagerObject final: public QObject {
	Q_OBJECT

public:
	explicit ManagerObject(SessionObject* session, QObject* parent = nullptr): QObject(parent), session(session) {}

	SessionObject* sessionObject() const { return this->session; }

	void notifySleep(bool starting) {
		if (starting) {
			if (this->sleeping) return;
			this->sleeping = true;
			emit prepareForSleep(true);
		} else {
			if (!this->sleeping) return;
			this->sleeping = false;
			emit prepareForSleep(false);
		}
	}

	void triggerSuspend(bool hibernate) {
		this->notifySleep(true);
		// Give listeners (e.g. Caelestia IdleMonitors) time to lock before Windows suspends.
		QTimer::singleShot(350, this, [this, hibernate] {
			SetSuspendState(hibernate ? TRUE : FALSE, FALSE, FALSE);
			this->notifySleep(false);
		});
	}

signals:
	void prepareForSleep(bool start);

private:
	SessionObject* session;
	bool sleeping = false;
};

class ManagerAdaptor final: public QDBusAbstractAdaptor {
	Q_OBJECT
	Q_CLASSINFO("D-Bus Interface", "org.freedesktop.login1.Manager")

public:
	explicit ManagerAdaptor(ManagerObject* manager): QDBusAbstractAdaptor(manager), manager(manager) {
		QObject::connect(manager, &ManagerObject::prepareForSleep, this, &ManagerAdaptor::PrepareForSleep);
	}

public slots:
	QDBusObjectPath GetSession(const QString&) { return QDBusObjectPath(QString::fromLatin1(kSessionPath)); }
	QDBusObjectPath GetSessionByPID(quint32) { return QDBusObjectPath(QString::fromLatin1(kSessionPath)); }

	QString CanHibernate() {
		SYSTEM_POWER_CAPABILITIES caps {};
		if (GetPwrCapabilities(&caps) && caps.SystemS4 && caps.HiberFilePresent) return u"yes"_s;
		return u"no"_s;
	}

	QString CanSuspend() {
		SYSTEM_POWER_CAPABILITIES caps {};
		if (GetPwrCapabilities(&caps) && (caps.SystemS1 || caps.SystemS2 || caps.SystemS3 || caps.AoAc)) return u"yes"_s;
		return u"no"_s;
	}

	QString CanHybridSleep() { return (this->CanSuspend() == u"yes" && this->CanHibernate() == u"yes") ? u"yes"_s : u"no"_s; }
	QString CanSuspendThenHibernate() { return this->CanSuspend(); }
	QString CanPowerOff() { return u"yes"_s; }
	QString CanReboot() { return u"yes"_s; }

	void PowerOff(bool) {
		QTimer::singleShot(50, [] { doExitWindows(EWX_POWEROFF); });
	}

	void Reboot(bool) {
		QTimer::singleShot(50, [] { doExitWindows(EWX_REBOOT); });
	}

	void Suspend(bool) { this->manager->triggerSuspend(false); }
	void Hibernate(bool) { this->manager->triggerSuspend(true); }
	void SuspendThenHibernate(bool) { this->manager->triggerSuspend(false); }
	void HybridSleep(bool) { this->manager->triggerSuspend(false); }

	void LockSession(const QString&) { this->manager->sessionObject()->emitLock(); }
	void LockSessions() { this->manager->sessionObject()->emitLock(); }
	void UnlockSession(const QString&) { this->manager->sessionObject()->emitUnlock(); }
	void UnlockSessions() { this->manager->sessionObject()->emitUnlock(); }

	void TerminateSession(const QString&) {
		QTimer::singleShot(50, [] { doExitWindows(EWX_LOGOFF); });
	}

	void TerminateUser(quint32) {
		QTimer::singleShot(50, [] { doExitWindows(EWX_LOGOFF); });
	}

signals:
	void PrepareForSleep(bool start);

private:
	ManagerObject* manager;
};

namespace {

ManagerObject* gManager = nullptr;

LRESULT CALLBACK powerWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
	if (msg == WM_POWERBROADCAST && gManager) {
		if (wParam == PBT_APMSUSPEND) gManager->notifySleep(true);
		else if (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND) gManager->notifySleep(false);
	}
	return DefWindowProcW(hwnd, msg, wParam, lParam);
}

HWND createPowerWindow() {
	WNDCLASSW wc {};
	wc.lpfnWndProc = powerWndProc;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.lpszClassName = L"RiceportLogindPowerWindow";
	RegisterClassW(&wc);
	return CreateWindowExW(
	    WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP,
	    0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr
	);
}

} // namespace

int main(int argc, char** argv) {
	QCoreApplication app(argc, argv);

	const auto root = riceportRoot();
	const auto runDir = root + u"/run/dbus"_s;
	const auto confPath = root + u"/etc/dbus-1/riceport-system.conf"_s;
	const auto addrPath = runDir + u"/system_bus_address"_s;
	QDir().mkpath(runDir);

	QLockFile lock(runDir + u"/riceport-logind.lock"_s);
	lock.setStaleLockTime(0);
	if (!lock.tryLock(0)) return 0;

	QFile::remove(addrPath);
	if (!ensureBusConfig(confPath)) return 1;

	BusDaemon daemon;
	if (!daemon.start(root, confPath)) return 1;

	auto bus = QDBusConnection::connectToBus(daemon.address, u"riceport-system"_s);
	if (!bus.isConnected()) return 1;

	SessionObject session;
	new SessionAdaptor(&session);
	ManagerObject manager(&session);
	new ManagerAdaptor(&manager);

	if (!bus.registerService(u"org.freedesktop.login1"_s)) return 1;
	if (!bus.registerObject(u"/org/freedesktop/login1"_s, &manager)) return 1;
	if (!bus.registerObject(QString::fromLatin1(kSessionPath), &session)) return 1;

	{
		QSaveFile out(addrPath);
		if (!out.open(QIODevice::WriteOnly | QIODevice::Text)) return 1;
		out.write(daemon.address.toUtf8() + '\n');
		if (!out.commit()) return 1;
	}

	gManager = &manager;
	HWND powerHwnd = createPowerWindow();

	QTimer watchdog;
	watchdog.setInterval(2000);
	QObject::connect(&watchdog, &QTimer::timeout, &app, [&] {
		if (!daemon.alive()) app.quit();
	});
	watchdog.start();

	const int code = app.exec();
	gManager = nullptr;
	if (powerHwnd) DestroyWindow(powerHwnd);
	QFile::remove(addrPath);
	return code;
}

#include "logind.moc"
