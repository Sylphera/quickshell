#include <windows.h>
#include <powrprof.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <fstream>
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

int lockAndWait(const std::wstring& tool) {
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

	if (words.empty()) return fail(tool, L"missing command");
	const auto& command = words.front();
	if (tool == L"riceport-session" && command == L"lock-and-wait") return lockAndWait(tool);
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
