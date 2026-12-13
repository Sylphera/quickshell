#include <qcoreapplication.h>
#include <qdir.h>
#include <qdiriterator.h>
#include <qfileinfo.h>
#include <qelapsedtimer.h>
#include <qevent.h>
#include <qfile.h>
#include <qfont.h>
#include <qfontdatabase.h>
#include <qguiapplication.h>
#include <qicon.h>
#include <qlist.h>
#include <qlockfile.h>
#include <qlogging.h>
#include <qplugin.h>
#include <qpointer.h>
#include <qprocess.h>
#include <qqml.h>
#include <qquickwindow.h>
#include <qrawfont.h>
#include <qstring.h>
#include <qthread.h>
#include <qtimer.h>

#include "main_stall.hpp"
#include "media_device_share.hpp"
#include "../core/logcat.hpp"
#include "../core/plugin.hpp"
#include "../window/popupwindow.hpp"
#include "animation_timing.hpp"
#include "appbar.hpp"
#include "desktopentry_backend.hpp"
#include "input_mask.hpp"
#include "linux_standardpaths.hpp"
#include "plugin_paths.hpp"
#include "system/browser_policies.hpp"
#include "system/terminal_theme.hpp"
#include "wm_mirror.hpp"
#include "wm_provider.hpp"
#include "file_engine.hpp"
#include "runtime.hpp"
#include "panel_window.hpp"
#include "shell_bridge_impl.hpp"
#include "taskbar.hpp"
#include "util.hpp"

#include <dwmapi.h>

Q_IMPORT_PLUGIN(QsWindowsSceneGraphPlugin);
Q_IMPORT_PLUGIN(QsKtxImagePlugin);

namespace {

QS_LOGGING_CATEGORY(logStartup, "quickshell.startup", QtWarningMsg);

constexpr const char* PERUSER_FONT_PREFIX = "jetbrainsmononerdfont-";
constexpr const char* PERUSER_FONT_REGULAR_FILE = "jetbrainsmononerdfont-regular.ttf";
constexpr const char* PERUSER_FONT_FAMILY = "JetBrainsMono Nerd Font";

bool allPeruserFontsPresent(const QDir& dir, const QDir& userFontsDir) {
	if (!userFontsDir.exists()) return false;

	auto iter = QDirIterator(
	    dir.path(),
	    {"*.ttf", "*.otf", "*.ttc"},
	    QDir::Files,
	    QDirIterator::Subdirectories
	);
	auto any = false;

	while (iter.hasNext()) {
		iter.next();
		auto name = iter.fileName();
		if (!name.startsWith(PERUSER_FONT_PREFIX, Qt::CaseInsensitive)) continue;
		any = true;
		if (!userFontsDir.exists(name)) return false;
	}

	return any;
}

void loadBundledFonts() {
	auto dir = QDir(QCoreApplication::applicationDirPath() + "/fonts");
	if (!dir.exists()) return;

	auto userFontsDir = QDir(qEnvironmentVariable("LocalAppData") + "/Microsoft/Windows/Fonts");
	auto skipPeruser = allPeruserFontsPresent(dir, userFontsDir);
	auto installedFamilies = QFontDatabase::families();

	enum class Select { NonPeruser, PeruserRegularOnly, PeruserAll };

	auto load = [&](Select which) {
		auto iter = QDirIterator(
		    dir.path(),
		    {"*.ttf", "*.otf", "*.ttc"},
		    QDir::Files,
		    QDirIterator::Subdirectories
		);

		while (iter.hasNext()) {
			auto path = iter.next();
			auto name = iter.fileName();
			auto isPeruser = name.startsWith(PERUSER_FONT_PREFIX, Qt::CaseInsensitive);

			if (which == Select::NonPeruser) {
				if (isPeruser) continue;
				auto family = QRawFont(path, 12).familyName();
				if (!family.isEmpty() && installedFamilies.contains(family, Qt::CaseInsensitive)) {
					qInfo() << "Using the installed" << family << "instead of the bundled" << name;
					continue;
				}
			} else if (which == Select::PeruserRegularOnly) {
				if (!isPeruser || name.compare(PERUSER_FONT_REGULAR_FILE, Qt::CaseInsensitive) != 0)
					continue;
			} else {
				if (!isPeruser) continue;
			}

			if (QFontDatabase::addApplicationFont(path) == -1) {
				qWarning() << "Failed to load bundled font" << path;
			}
		}
	};

	auto timer = QElapsedTimer();
	timer.start();
	load(Select::NonPeruser);

	if (!skipPeruser) load(Select::PeruserRegularOnly);
	qCDebug(logStartup) << "Added the bundled font files in" << timer.restart() << "ms";

	if (!QFontDatabase::families().contains(QString(PERUSER_FONT_FAMILY))) {
		load(Select::PeruserAll);
	}
	qCDebug(logStartup) << "Listed the system fonts in" << timer.restart() << "ms";

	QFont::insertSubstitution("JetBrains Mono NF", PERUSER_FONT_FAMILY);
	QFont::insertSubstitution("JetBrains Mono", PERUSER_FONT_FAMILY);
}

void addBundledIconPath() {
	auto dir = QCoreApplication::applicationDirPath() + "/icons";
	if (!QDir(dir).exists()) return;

	auto paths = QIcon::fallbackSearchPaths();
	if (!paths.contains(dir)) paths.prepend(dir);
	QIcon::setFallbackSearchPaths(paths);
}

void setCloaked(QWindow* window, bool cloaked) {
	if (window == nullptr || window->handle() == nullptr) return;
	BOOL value = cloaked ? TRUE : FALSE;
	DwmSetWindowAttribute(qs::windows::hwndOf(window), DWMWA_CLOAK, &value, sizeof(value));
}

class FirstFrameCloak: public QObject {
public:
	bool eventFilter(QObject* object, QEvent* event) override {
		if (event->type() != QEvent::PlatformSurface) return false;

		auto* surfaceEvent = static_cast<QPlatformSurfaceEvent*>(event);
		if (surfaceEvent->surfaceEventType() != QPlatformSurfaceEvent::SurfaceCreated) return false;

		auto* window = qobject_cast<QQuickWindow*>(object);
		if (window == nullptr || window->parent() != nullptr || window->type() != Qt::Window) return false;
		if (qobject_cast<qs::windows::WinProxiedWindow*>(window) != nullptr) return false;

		setCloaked(window, true);

		auto uncloak = [guard = QPointer<QQuickWindow>(window)]() {
			if (guard != nullptr && guard->property("qsPopIn").toBool()) return;
			setCloaked(guard, false);
		};
		QObject::connect(
		    window,
		    &QQuickWindow::frameSwapped,
		    window,
		    uncloak,
		    static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::SingleShotConnection)
		);
		QTimer::singleShot(2000, window, uncloak);

		return false;
	}
};

void ensureSystemBus() {
	if (qEnvironmentVariableIsSet("DBUS_SYSTEM_BUS_ADDRESS")) return;
	const auto root = riceport::runtime::linuxRoot();
	if (root.isEmpty()) return;
	const auto runDir = root + QStringLiteral("/run/dbus");
	const auto addrPath = runDir + QStringLiteral("/system_bus_address");
	const auto lockPath = runDir + QStringLiteral("/riceport-logind.lock");
	QDir().mkpath(runDir);

	auto readAddress = [&]() -> QByteArray {
		QFile file(addrPath);
		if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
		return file.readAll().trimmed();
	};

	bool running = false;
	{
		QLockFile probe(lockPath);
		probe.setStaleLockTime(0);
		if (probe.tryLock(0)) {
			probe.unlock();
		} else if (probe.error() == QLockFile::LockFailedError) {
			running = true;
		}
	}

	if (!running) {
		const auto logind = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("riceport-logind.exe"));
		if (!QFileInfo::exists(logind)) return;
		QFile::remove(addrPath);
		QProcess::startDetached(logind, {});
	}

	QElapsedTimer wait;
	wait.start();
	while (wait.elapsed() < 2000) {
		const auto addr = readAddress();
		if (!addr.isEmpty()) {
			qputenv("DBUS_SYSTEM_BUS_ADDRESS", addr);
			return;
		}
		QThread::msleep(25);
	}
}

class WindowsPlugin: public QsEnginePlugin {
	QString name() override { return "windows"; }
	QList<QString> dependencies() override { return {"window"}; }

	bool applies() override { return QGuiApplication::platformName() == "windows"; }

	void init() override {
		qs::windows::startMainStallWatch();
		qs::windows::shareMediaDecoderDevice();
		qs::windows::installShellBridge();
		if (riceport::runtime::isLinuxShell()) {
			riceport::runtime::installFileEngine();
			qs::windows::redirectDotPluginPaths();
			qs::windows::startTerminalTheme();
			qs::windows::startBrowserPolicies();
			for (const auto* name: {"HYPRLAND_INSTANCE_SIGNATURE", "XDG_RUNTIME_DIR", "PYTHONUTF8"}) {
				if (qEnvironmentVariableIsSet(name)) continue;
				const auto value = riceport::runtime::environmentValue(QString::fromLatin1(name));
				if (!value.isEmpty()) qputenv(name, value.toUtf8());
			}
			ensureSystemBus();
		}
		if (riceport::runtime::isLinuxShell() && qEnvironmentVariableIntValue("RICEPORT_ISOLATED") == 0) {
			qs::windows::WmMirror::instance()->loadHyprlandConfig();
		}
		if (qEnvironmentVariableIntValue("RICEPORT_ISOLATED") == 0) {
			qs::windows::startWmProvider();
			qs::windows::TaskbarManager::instance()->setAlwaysHidden(true);
		}
		qs::windows::optOutOfProcessPowerThrottling();
		qs::windows::WinAppBar::removeStale();
		qs::windows::installAnimationTiming();
		auto timer = QElapsedTimer();
		timer.start();
		loadBundledFonts();
		qCDebug(logStartup) << "Loaded bundled fonts in" << timer.restart() << "ms";
		addBundledIconPath();
		qs::windows::WindowsDesktopEntryBackend::install();
		ProxyPopupWindow::setInputMaskHandler([](QWindow* window, const QRegion* region) {
			auto* tracker = qs::windows::InputMaskTracker::instance();
			if (region != nullptr) {
				tracker->setMask(window, *region);
			} else {
				tracker->remove(window);
			}
		});
		QCoreApplication::instance()->installEventFilter(new FirstFrameCloak());
		qCDebug(logStartup) << "Installed the desktop entry backend in" << timer.restart() << "ms";
	}

	void registerTypes() override {
		qs::windows::LinuxStandardPaths::registerForLinuxShells();
		qmlRegisterType<qs::windows::WinPanelInterface>(
		    "Quickshell._WindowsOverlay",
		    1,
		    0,
		    "PanelWindow"
		);

		qmlRegisterModuleImport(
		    "Quickshell",
		    QQmlModuleImportModuleAny,
		    "Quickshell._WindowsOverlay",
		    QQmlModuleImportLatest
		);
	}
};

QS_REGISTER_PLUGIN(WindowsPlugin);

} // namespace
