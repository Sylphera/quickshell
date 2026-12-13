#include <windows.h>
#include <bcrypt.h>
#include <powrprof.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {

int fail(const std::wstring& tool, const std::wstring& message) {
	std::fwprintf(stderr, L"%ls: %ls\n", tool.c_str(), message.c_str());
	return 1;
}

std::wstring environment(const wchar_t* name) {
	const auto size = GetEnvironmentVariableW(name, nullptr, 0);
	if (size == 0) return {};
	std::wstring value(size, L'\0');
	value.resize(GetEnvironmentVariableW(name, value.data(), size));
	return value;
}

std::wstring trim(const std::wstring& text) {
	const auto first = text.find_first_not_of(L" \t\r\n");
	if (first == std::wstring::npos) return {};
	return text.substr(first, text.find_last_not_of(L" \t\r\n") - first + 1);
}

std::wstring riceportRoot() {
	auto root = environment(L"RICEPORT_ROOT");
	if (!root.empty()) return root;
	root = environment(L"LOCALAPPDATA");
	return root.empty() ? std::wstring() : root + L"\\Riceport\\root";
}

std::wstring homeDirectory() {
	auto home = environment(L"HOME");
	if (home.starts_with(L"/")) {
		const auto root = riceportRoot();
		if (home.size() > 2 && home[2] == L'/' && std::iswalpha(home[1])) home = std::wstring(1, home[1]) + L":" + home.substr(2);
		else home = root + home;
	}
	if (home.empty()) home = riceportRoot() + L"\\home\\" + environment(L"USERNAME");
	return home;
}

std::map<std::wstring, std::wstring> hypridleGeneral() {
	auto config = environment(L"XDG_CONFIG_HOME");
	if (config.empty() || config.starts_with(L"/")) config = homeDirectory() + L"\\.config";
	std::wifstream file(config + L"\\hypr\\hypridle.conf");
	std::map<std::wstring, std::wstring> variables;
	std::map<std::wstring, std::wstring> general;
	std::wstring line;
	std::wstring section;
	while (std::getline(file, line)) {
		const auto comment = line.find(L'#');
		if (comment != std::wstring::npos) line.resize(comment);
		line = trim(line);
		if (line.empty()) continue;
		if (line.ends_with(L"{")) {
			section = trim(line.substr(0, line.size() - 1));
			continue;
		}
		if (line == L"}") {
			section.clear();
			continue;
		}
		const auto equals = line.find(L'=');
		if (equals == std::wstring::npos) continue;
		const auto key = trim(line.substr(0, equals));
		auto value = trim(line.substr(equals + 1));
		for (const auto& [name, replacement]: variables) {
			for (auto at = value.find(name); at != std::wstring::npos; at = value.find(name, at + replacement.size()))
				value.replace(at, name.size(), replacement);
		}
		if (key.starts_with(L"$")) variables[key] = value;
		else if (section == L"general") general[key] = value;
	}
	return general;
}

bool runShell(const std::wstring& command, DWORD waitMs) {
	if (command.empty()) return false;
	auto line = L"\"" + riceportRoot() + L"\\usr\\bin\\bash.exe\" -c \"";
	for (auto ch: command) {
		if (ch == L'"' || ch == L'\\') line += L'\\';
		line += ch;
	}
	line += L'"';
	STARTUPINFOW startup {sizeof(startup)};
	PROCESS_INFORMATION process {};
	if (!CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup,
	                    &process))
		return false;
	if (waitMs > 0) WaitForSingleObject(process.hProcess, waitMs);
	CloseHandle(process.hThread);
	CloseHandle(process.hProcess);
	return true;
}

bool enableShutdownPrivilege() {
	HANDLE token = nullptr;
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) return false;
	TOKEN_PRIVILEGES privileges {};
	privileges.PrivilegeCount = 1;
	privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
	const auto ok = LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME, &privileges.Privileges[0].Luid)
	             && AdjustTokenPrivileges(token, FALSE, &privileges, 0, nullptr, nullptr)
	             && GetLastError() == ERROR_SUCCESS;
	CloseHandle(token);
	return ok;
}

bool sendLogin1Signal(const std::wstring& method) {
	std::wstring addr = environment(L"DBUS_SYSTEM_BUS_ADDRESS");
	if (addr.empty()) {
		std::wifstream file(riceportRoot() + L"\\run\\dbus\\system_bus_address");
		std::getline(file, addr);
		addr = trim(addr);
	}
	if (addr.empty()) return false;
	SetEnvironmentVariableW(L"DBUS_SYSTEM_BUS_ADDRESS", addr.c_str());
	const auto exe = riceportRoot() + L"\\ucrt64\\bin\\dbus-send.exe";
	std::wstring cmd = L"\"" + exe
	                 + L"\" --system --type=method_call --print-reply --dest=org.freedesktop.login1 "
	                   L"/org/freedesktop/login1 org.freedesktop.login1.Manager." + method;
	STARTUPINFOW startup {sizeof(startup)};
	PROCESS_INFORMATION process {};
	if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup,
	                    &process))
		return false;
	WaitForSingleObject(process.hProcess, 3000);
	DWORD code = 1;
	GetExitCodeProcess(process.hProcess, &code);
	CloseHandle(process.hThread);
	CloseHandle(process.hProcess);
	return code == 0;
}

int lockSession(const std::wstring& tool) {
	const auto general = hypridleGeneral();
	const auto found = general.find(L"lock_cmd");
	if (found != general.end()) return runShell(found->second, 0) ? 0 : fail(tool, L"cannot run lock_cmd");
	return sendLogin1Signal(L"LockSessions") ? 0 : fail(tool, L"no lock_cmd and logind bus unavailable");
}

int unlockSession(const std::wstring& tool) {
	return sendLogin1Signal(L"UnlockSessions") ? 0 : fail(tool, L"logind bus unavailable");
}

int sleep(const std::wstring& tool, bool hibernate) {
	const auto general = hypridleGeneral();
	if (auto found = general.find(L"before_sleep_cmd"); found != general.end()) runShell(found->second, 3000);
	if (!SetSuspendState(hibernate, FALSE, FALSE)) return fail(tool, hibernate ? L"cannot hibernate" : L"cannot suspend");
	if (auto found = general.find(L"after_sleep_cmd"); found != general.end()) runShell(found->second, 0);
	return 0;
}

int exitWindows(const std::wstring& tool, UINT flags) {
	if (flags != EWX_LOGOFF) enableShutdownPrivilege();
	if (!ExitWindowsEx(flags, SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_MINOR_OTHER | SHTDN_REASON_FLAG_PLANNED))
		return fail(tool, L"Windows refused");
	return 0;
}

int rebootToFirmware(const std::wstring& tool) {
	SHELLEXECUTEINFOW info {};
	info.cbSize = sizeof(info);
	info.fMask = SEE_MASK_NOCLOSEPROCESS;
	info.lpVerb = L"runas";
	info.lpFile = L"shutdown.exe";
	info.lpParameters = L"/r /fw /t 0";
	info.nShow = SW_HIDE;
	if (!ShellExecuteExW(&info)) return fail(tool, L"administrator rights were not granted");
	if (info.hProcess) CloseHandle(info.hProcess);
	return 0;
}

bool workstationLocked() {
	auto* desktop = OpenInputDesktop(0, FALSE, DESKTOP_SWITCHDESKTOP);
	if (desktop == nullptr) return true;
	CloseDesktop(desktop);
	return false;
}

bool sendHelperLockPolicy(std::int32_t action) {
	struct HelperRequest {
		std::uint32_t magic = 0x52505748;
		std::uint32_t version = 8;
		std::uint32_t op = 14; // Op::DisableLockWorkstation
		std::uint32_t flags = 0;
		std::uint64_t hwnd = 0;
		std::uint64_t after = 0;
		std::int32_t x = 0;
		std::int32_t y = 0;
		std::int32_t cx = 0;
		std::int32_t cy = 0;
		std::int32_t command = 0;
		std::int32_t reserved = 0;
		WINDOWPLACEMENT placement {};
	};
	struct HelperReply {
		std::uint32_t magic = 0;
		std::uint32_t ok = 0;
		std::uint32_t error = 0;
		std::uint32_t reserved = 0;
	};
	DWORD session = 0;
	ProcessIdToSessionId(GetCurrentProcessId(), &session);
	const auto pipeName = L"\\\\.\\pipe\\riceport-wm-" + std::to_wstring(session);
	HANDLE pipe = CreateFileW(
	    pipeName.c_str(),
	    GENERIC_READ | GENERIC_WRITE,
	    0,
	    nullptr,
	    OPEN_EXISTING,
	    SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
	    nullptr
	);
	if (pipe == INVALID_HANDLE_VALUE) return false;
	DWORD mode = PIPE_READMODE_MESSAGE;
	bool ok = false;
	if (SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr)) {
		HelperRequest req;
		req.command = action;
		HelperReply rep;
		DWORD read = 0;
		ok = TransactNamedPipe(pipe, &req, sizeof(req), &rep, sizeof(rep), &read, nullptr) != FALSE
		  && read == sizeof(rep) && rep.magic == 0x52505748 && rep.ok != 0;
	}
	CloseHandle(pipe);
	return ok;
}

int lockAndWait(const std::wstring& tool) {
	// If the elevated helper is suppressing Win+L via DisableLockWorkstation, temporarily suspend it so
	// LockWorkStation() succeeds for the emergency native lock fallback, then restore it once unlocked.
	const bool suspended = sendHelperLockPolicy(2); // LockPolicySuspend
	struct ResumeGuard {
		bool active = false;
		~ResumeGuard() {
			if (active) sendHelperLockPolicy(3); // LockPolicyResume
		}
	} resume {suspended};

	if (!LockWorkStation()) return fail(tool, L"Windows did not lock");
	auto locked = false;
	for (int i = 0; i < 100 && !locked; ++i) {
		Sleep(50);
		locked = workstationLocked();
	}
	if (!locked) return fail(tool, L"Windows did not lock");
	while (workstationLocked()) Sleep(250);
	return 0;
}

std::wstring lockPasswordFile() {
	auto local = environment(L"LOCALAPPDATA");
	if (local.empty()) return {};
	return local + L"\\Riceport\\state\\lock-password";
}

std::string hexEncode(const unsigned char* data, size_t size) {
	static constexpr char kHex[] = "0123456789abcdef";
	std::string out;
	out.reserve(size * 2);
	for (size_t i = 0; i < size; ++i) {
		out.push_back(kHex[(data[i] >> 4) & 0xF]);
		out.push_back(kHex[data[i] & 0xF]);
	}
	return out;
}

std::string wideToUtf8(const std::wstring& w) {
	if (w.empty()) return {};
	const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
	if (n <= 0) return {};
	std::string out(static_cast<size_t>(n), '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
	return out;
}

bool readHiddenLine(const wchar_t* prompt, std::string& outUtf8) {
	outUtf8.clear();
	HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
	DWORD mode = 0;
	const bool isConsole = (in != INVALID_HANDLE_VALUE && GetConsoleMode(in, &mode) != FALSE);
	if (isConsole) {
		std::fwprintf(stderr, L"%ls", prompt);
		std::fflush(stderr);
		SetConsoleMode(in, mode & ~(ENABLE_ECHO_INPUT | ENABLE_LINE_INPUT));
		std::wstring line;
		wchar_t ch = 0;
		DWORD read = 0;
		while (ReadConsoleW(in, &ch, 1, &read, nullptr) && read == 1) {
			if (ch == L'\r' || ch == L'\n') break;
			if (ch == L'\b' || ch == 127) {
				if (!line.empty()) line.pop_back();
			} else if (ch == 3) {
				SetConsoleMode(in, mode);
				std::fputwc(L'\n', stderr);
				if (!line.empty()) SecureZeroMemory(line.data(), line.size() * sizeof(wchar_t));
				return false;
			} else {
				line.push_back(ch);
			}
		}
		SetConsoleMode(in, mode);
		std::fputwc(L'\n', stderr);
		outUtf8 = wideToUtf8(line);
		if (!line.empty()) SecureZeroMemory(line.data(), line.size() * sizeof(wchar_t));
		return true;
	}
	if (!std::getline(std::cin, outUtf8)) return false;
	if (!outUtf8.empty() && outUtf8.back() == '\r') outUtf8.pop_back();
	return true;
}

int writeLockPasswordHash(const std::wstring& tool, std::string& secret) {
	constexpr ULONGLONG kIterations = 210000;
	constexpr ULONG kSaltBytes = 16;
	constexpr ULONG kHashBytes = 32;

	if (secret.empty()) return fail(tool, L"password cannot be empty");
	unsigned char salt[kSaltBytes] {};
	if (BCryptGenRandom(nullptr, salt, kSaltBytes, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
		SecureZeroMemory(secret.data(), secret.size());
		return fail(tool, L"could not generate salt");
	}
	BCRYPT_ALG_HANDLE alg = nullptr;
	if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0) {
		SecureZeroMemory(secret.data(), secret.size());
		return fail(tool, L"could not open SHA256 provider");
	}
	unsigned char hash[kHashBytes] {};
	const auto status = BCryptDeriveKeyPBKDF2(
	    alg,
	    reinterpret_cast<PUCHAR>(secret.data()),
	    static_cast<ULONG>(secret.size()),
	    salt,
	    kSaltBytes,
	    kIterations,
	    hash,
	    kHashBytes,
	    0
	);
	SecureZeroMemory(secret.data(), secret.size());
	BCryptCloseAlgorithmProvider(alg, 0);
	if (status != 0) return fail(tool, L"could not derive password hash");

	const auto path = lockPasswordFile();
	if (path.empty()) return fail(tool, L"LOCALAPPDATA is not set");
	std::error_code ec;
	std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	if (!out) return fail(tool, L"could not write lock password file");
	out << "pbkdf2-sha256$" << kIterations << '$' << hexEncode(salt, kSaltBytes) << '$' << hexEncode(hash, kHashBytes);
	out.flush();
	if (!out) return fail(tool, L"could not flush lock password file");
	std::puts("Lock password updated.");
	return 0;
}

int setLockPasswordCmd(const std::wstring& tool) {
	std::string first;
	std::string second;
	if (!readHiddenLine(L"New Riceport lock password/PIN: ", first)) return 1;
	if (first.empty()) return fail(tool, L"password cannot be empty");
	if (!readHiddenLine(L"Confirm password/PIN: ", second)) {
		SecureZeroMemory(first.data(), first.size());
		return 1;
	}
	const bool same = (first == second);
	SecureZeroMemory(second.data(), second.size());
	if (!same) {
		SecureZeroMemory(first.data(), first.size());
		return fail(tool, L"passwords do not match");
	}
	return writeLockPasswordHash(tool, first);
}

int clearLockPasswordCmd(const std::wstring& tool) {
	const auto path = lockPasswordFile();
	if (path.empty()) return fail(tool, L"LOCALAPPDATA is not set");
	std::error_code ec;
	std::filesystem::remove(path, ec);
	std::puts("Lock password cleared (Windows account password will be used).");
	return 0;
}

int lockPasswordStatusCmd() {
	const auto path = lockPasswordFile();
	const bool exists = !path.empty() && std::filesystem::exists(path);
	std::puts(exists ? "riceport lock password: set" : "riceport lock password: not set");
	return 0;
}

int powerAction(const std::wstring& tool, const std::wstring& action, const std::vector<std::wstring>& options) {
	const auto firmware = std::ranges::find(options, L"--firmware-setup") != options.end();
	if (action == L"suspend" || action == L"suspend-then-hibernate" || action == L"hybrid-sleep") return sleep(tool, false);
	if (action == L"hibernate") return sleep(tool, true);
	if (action == L"poweroff" || action == L"halt") return exitWindows(tool, EWX_POWEROFF);
	if (action == L"reboot") return firmware ? rebootToFirmware(tool) : exitWindows(tool, EWX_REBOOT);
	return -1;
}

}

int wmain(int argc, wchar_t** argv) {
	std::wstring tool = argv[0];
	tool = tool.substr(tool.find_last_of(L"\\/") + 1);
	if (const auto dot = tool.rfind(L'.'); dot != std::wstring::npos) tool.resize(dot);
	for (auto& ch: tool) ch = static_cast<wchar_t>(std::towlower(ch));

	std::vector<std::wstring> words;
	std::vector<std::wstring> options;
	for (int i = 1; i < argc; ++i) {
		std::wstring argument = argv[i];
		(argument.starts_with(L"-") ? options : words).push_back(argument);
	}

	if (tool == L"hyprland") {
		Sleep(INFINITE);
		return 0;
	}
	if (tool == L"reboot" || tool == L"poweroff" || tool == L"halt") return powerAction(tool, tool, options);

	if (tool == L"passwd") {
		if (std::ranges::find(options, L"-h") != options.end() || std::ranges::find(options, L"--help") != options.end()) {
			std::puts("Usage: passwd [-d|--delete] [-S|--status]");
			return 0;
		}
		if (std::ranges::find(options, L"-d") != options.end() || std::ranges::find(options, L"--delete") != options.end()) {
			return clearLockPasswordCmd(tool);
		}
		if (std::ranges::find(options, L"-S") != options.end() || std::ranges::find(options, L"--status") != options.end()) {
			return lockPasswordStatusCmd();
		}
		return setLockPasswordCmd(tool);
	}

	if (words.empty()) return fail(tool, L"missing command");
	const auto& command = words.front();
	if (tool == L"riceport-session") {
		if (command == L"lock-and-wait") return lockAndWait(tool);
		if (command == L"set-password") return setLockPasswordCmd(tool);
		if (command == L"clear-password") return clearLockPasswordCmd(tool);
		if (command == L"has-password") return lockPasswordStatusCmd();
	}
	if (tool == L"loginctl") {
		if (command == L"lock-session" || command == L"lock-sessions") return lockSession(tool);
		if (command == L"unlock-session" || command == L"unlock-sessions") return unlockSession(tool);
		if (command == L"terminate-session" || command == L"terminate-user" || command == L"kill-session")
			return exitWindows(tool, EWX_LOGOFF);
	}
	if (tool == L"systemctl" && std::ranges::find(options, L"--user") != options.end())
		return fail(tool, L"user services are not available on Windows");
	if (const auto result = powerAction(tool, command, options); result >= 0) return result;
	return fail(tool, L"'" + command + L"' is not available on Windows");
}
