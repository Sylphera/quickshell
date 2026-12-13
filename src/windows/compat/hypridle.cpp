#include <windows.h>
#include <powerbase.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cwctype>
#include <fstream>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {

struct Listener {
	std::uint64_t timeoutSec = 0;
	std::wstring onTimeout;
	std::wstring onResume;
	bool ignoreInhibit = false;
	bool fired = false;
};

struct Config {
	std::wstring lockCmd;
	std::wstring unlockCmd;
	std::wstring beforeSleepCmd;
	std::wstring afterSleepCmd;
	bool ignoreDbusInhibit = false;
	bool ignoreSystemdInhibit = false;
	std::vector<Listener> listeners;
};

struct Runtime {
	Config config;
	DWORD activityTick = 0;
	bool verbose = false;
	bool quiet = false;
};

Runtime gRuntime;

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

std::wstring toLower(std::wstring text) {
	for (auto& ch: text) ch = static_cast<wchar_t>(std::towlower(ch));
	return text;
}

std::wstring utf8ToWide(const std::string& utf8) {
	if (utf8.empty()) return {};
	const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
	if (n <= 0) return {};
	std::wstring out(static_cast<size_t>(n), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
	return out;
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
		if (home.size() > 2 && home[2] == L'/' && std::iswalpha(home[1])) {
			home = std::wstring(1, home[1]) + L":" + home.substr(2);
		} else {
			home = root + home;
		}
	}
	if (home.empty()) home = riceportRoot() + L"\\home\\" + environment(L"USERNAME");
	return home;
}

std::wstring resolvePath(std::wstring path) {
	if (path.starts_with(L"~/")) {
		path = homeDirectory() + L"\\" + path.substr(2);
	} else if (path.starts_with(L"/")) {
		if (path.size() > 2 && path[2] == L'/' && std::iswalpha(path[1])) {
			path = std::wstring(1, path[1]) + L":" + path.substr(2);
		} else {
			path = riceportRoot() + path;
		}
	}
	for (auto& ch: path) {
		if (ch == L'/') ch = L'\\';
	}
	return path;
}

std::wstring defaultConfigPath() {
	auto config = environment(L"XDG_CONFIG_HOME");
	if (config.empty()) {
		config = homeDirectory() + L"\\.config";
	} else {
		config = resolvePath(config);
	}
	return config + L"\\hypr\\hypridle.conf";
}

std::wstring stripComment(const std::wstring& line) {
	bool inSingle = false;
	bool inDouble = false;
	for (size_t i = 0; i < line.size(); ++i) {
		const wchar_t ch = line[i];
		if (ch == L'\\' && inDouble && i + 1 < line.size()) {
			++i;
			continue;
		}
		if (ch == L'\'' && !inDouble) {
			inSingle = !inSingle;
		} else if (ch == L'"' && !inSingle) {
			inDouble = !inDouble;
		} else if (ch == L'#' && !inSingle && !inDouble) {
			if (i + 1 < line.size() && line[i + 1] == L'#') {
				++i;
				continue;
			}
			return line.substr(0, i);
		}
	}
	return line;
}

std::wstring expandVariables(std::wstring value, const std::map<std::wstring, std::wstring>& vars) {
	std::vector<std::pair<std::wstring, std::wstring>> ordered(vars.begin(), vars.end());
	std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
		return a.first.size() > b.first.size();
	});
	for (int pass = 0; pass < 4; ++pass) {
		bool changed = false;
		for (const auto& [name, replacement]: ordered) {
			size_t at = 0;
			while ((at = value.find(name, at)) != std::wstring::npos) {
				value.replace(at, name.size(), replacement);
				at += replacement.size();
				changed = true;
			}
		}
		if (!changed) break;
	}
	return value;
}

bool parseBool(const std::wstring& value) {
	const auto v = toLower(trim(value));
	return v == L"true" || v == L"yes" || v == L"on" || v == L"1";
}

bool loadConfig(const std::wstring& path, Config& out) {
	std::ifstream file(path, std::ios::binary);
	if (!file.is_open()) return false;

	std::map<std::wstring, std::wstring> variables;
	std::wstring section;
	Listener currentListener;
	bool inListener = false;

	std::string rawLine;
	while (std::getline(file, rawLine)) {
		if (!rawLine.empty() && rawLine.back() == '\r') rawLine.pop_back();
		auto line = trim(stripComment(utf8ToWide(rawLine)));
		if (line.empty()) continue;

		if (line.ends_with(L"{")) {
			section = toLower(trim(line.substr(0, line.size() - 1)));
			if (section == L"listener") {
				currentListener = Listener {};
				inListener = true;
			}
			continue;
		}
		if (line == L"}") {
			if (inListener) {
				if (currentListener.timeoutSec > 0
				    && (!currentListener.onTimeout.empty() || !currentListener.onResume.empty()))
				{
					out.listeners.push_back(std::move(currentListener));
				}
				inListener = false;
			}
			section.clear();
			continue;
		}

		const auto eq = line.find(L'=');
		if (eq == std::wstring::npos) continue;
		const auto key = trim(line.substr(0, eq));
		auto value = expandVariables(trim(line.substr(eq + 1)), variables);

		if (key.starts_with(L"$")) {
			variables[key] = value;
			continue;
		}

		const auto lowerKey = toLower(key);
		if (section == L"general") {
			if (lowerKey == L"lock_cmd") out.lockCmd = value;
			else if (lowerKey == L"unlock_cmd") out.unlockCmd = value;
			else if (lowerKey == L"before_sleep_cmd") out.beforeSleepCmd = value;
			else if (lowerKey == L"after_sleep_cmd") out.afterSleepCmd = value;
			else if (lowerKey == L"ignore_dbus_inhibit") out.ignoreDbusInhibit = parseBool(value);
			else if (lowerKey == L"ignore_systemd_inhibit") out.ignoreSystemdInhibit = parseBool(value);
		} else if (inListener) {
			if (lowerKey == L"timeout") {
				try {
					const auto secs = std::stoull(value);
					currentListener.timeoutSec = secs;
				} catch (...) {
					currentListener.timeoutSec = 0;
				}
			} else if (lowerKey == L"on-timeout" || lowerKey == L"on_timeout") {
				currentListener.onTimeout = value;
			} else if (lowerKey == L"on-resume" || lowerKey == L"on_resume") {
				currentListener.onResume = value;
			} else if (lowerKey == L"ignore_inhibit") {
				currentListener.ignoreInhibit = parseBool(value);
			}
		}
	}
	return true;
}

void ensureChildEnvironment() {
	const auto root = riceportRoot();
	const auto localAppData = environment(L"LOCALAPPDATA");
	auto path = environment(L"PATH");
	std::wstring prefix;
	if (!localAppData.empty()) prefix += localAppData + L"\\Riceport\\app;";
	if (!root.empty()) {
		prefix += root + L"\\riceport\\bin;" + root + L"\\ucrt64\\bin;" + root + L"\\usr\\bin;";
	}
	if (!prefix.empty()) {
		SetEnvironmentVariableW(L"PATH", (prefix + path).c_str());
	}

	if (environment(L"DBUS_SYSTEM_BUS_ADDRESS").empty() && !root.empty()) {
		std::ifstream busFile(root + L"\\run\\dbus\\system_bus_address");
		std::string line;
		if (std::getline(busFile, line)) {
			const auto addr = trim(utf8ToWide(line));
			if (!addr.empty()) SetEnvironmentVariableW(L"DBUS_SYSTEM_BUS_ADDRESS", addr.c_str());
		}
	}
}

void runShell(const std::wstring& command, DWORD waitMs) {
	if (command.empty()) return;
	if (gRuntime.verbose && !gRuntime.quiet) {
		std::fwprintf(stderr, L"hypridle: exec: %ls\n", command.c_str());
		std::fflush(stderr);
	}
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
	{
		return;
	}
	if (waitMs > 0) WaitForSingleObject(process.hProcess, waitMs);
	CloseHandle(process.hThread);
	CloseHandle(process.hProcess);
}

DWORD lastInputTick() {
	LASTINPUTINFO info {.cbSize = sizeof(LASTINPUTINFO), .dwTime = 0};
	if (!GetLastInputInfo(&info)) return GetTickCount();
	return info.dwTime;
}

bool displayInhibited() {
	EXECUTION_STATE state = 0;
	if (CallNtPowerInformation(SystemExecutionState, nullptr, 0, &state, sizeof(state)) != 0) return false;
	return (state & ES_DISPLAY_REQUIRED) != 0;
}

void checkIdle() {
	const DWORD now = GetTickCount();
	const DWORD input = lastInputTick();

	if (static_cast<std::int32_t>(input - gRuntime.activityTick) > 0) {
		gRuntime.activityTick = input;
		for (auto& listener: gRuntime.config.listeners) {
			if (listener.fired) {
				listener.fired = false;
				if (!listener.onResume.empty()) runShell(listener.onResume, 0);
			}
		}
		return;
	}

	const bool inhibited =
	    !gRuntime.config.ignoreDbusInhibit && !gRuntime.config.ignoreSystemdInhibit && displayInhibited();

	const auto idleMs = static_cast<std::uint64_t>(now - gRuntime.activityTick);
	for (auto& listener: gRuntime.config.listeners) {
		if (listener.fired) continue;
		if (inhibited && !listener.ignoreInhibit) continue;
		if (idleMs >= listener.timeoutSec * 1000ULL) {
			listener.fired = true;
			if (!listener.onTimeout.empty()) runShell(listener.onTimeout, 0);
		}
	}

	if (inhibited) {
		// Pause idle countdown while display is actively inhibited (video, game, IdleInhibitor).
		bool anyUninhibited = false;
		for (const auto& listener: gRuntime.config.listeners) {
			if (listener.ignoreInhibit) {
				anyUninhibited = true;
				break;
			}
		}
		if (!anyUninhibited) gRuntime.activityTick = now;
	}
}

LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
	if (message == WM_TIMER && wParam == 1) {
		checkIdle();
		return 0;
	}
	if (message == WM_POWERBROADCAST) {
		if (wParam == PBT_APMSUSPEND) {
			if (!gRuntime.config.beforeSleepCmd.empty()) {
				runShell(gRuntime.config.beforeSleepCmd, 3000);
			}
		} else if (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND) {
			gRuntime.activityTick = GetTickCount();
			for (auto& listener: gRuntime.config.listeners) listener.fired = false;
			if (!gRuntime.config.afterSleepCmd.empty()) {
				runShell(gRuntime.config.afterSleepCmd, 0);
			}
		}
		return TRUE;
	}
	if (message == WM_DESTROY) {
		PostQuitMessage(0);
		return 0;
	}
	return DefWindowProcW(hwnd, message, wParam, lParam);
}

void printHelp() {
	std::fwprintf(stdout,
	              L"Usage: hypridle [options]\n"
	              L"  -c, --config <path>   Path to hypridle.conf\n"
	              L"  -q, --quiet           Suppress log messages\n"
	              L"  -v, --verbose         Enable verbose logging\n"
	              L"  -V, --version         Show version\n"
	              L"  -h, --help            Show this help\n");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
	std::wstring customConfig;
	for (int i = 1; i < argc; ++i) {
		const std::wstring arg = argv[i];
		if ((arg == L"-c" || arg == L"--config") && i + 1 < argc) {
			customConfig = argv[++i];
		} else if (arg == L"-q" || arg == L"--quiet") {
			gRuntime.quiet = true;
		} else if (arg == L"-v" || arg == L"--verbose") {
			gRuntime.verbose = true;
		} else if (arg == L"-V" || arg == L"--version") {
			std::fwprintf(stdout, L"hypridle 0.1.7 (Riceport Windows compat)\n");
			return 0;
		} else if (arg == L"-h" || arg == L"--help") {
			printHelp();
			return 0;
		}
	}

	HANDLE singleInstance = nullptr;
	if (customConfig.empty()) {
		singleInstance = CreateMutexW(nullptr, TRUE, L"Local\\RiceportHypridle");
		if (singleInstance != nullptr && GetLastError() == ERROR_ALREADY_EXISTS) {
			CloseHandle(singleInstance);
			return 0;
		}
	}

	const auto configPath = customConfig.empty() ? defaultConfigPath() : resolvePath(customConfig);
	if (!loadConfig(configPath, gRuntime.config)) {
		if (!gRuntime.quiet) {
			std::fwprintf(stderr, L"hypridle: cannot open config %ls\n", configPath.c_str());
		}
		if (singleInstance != nullptr) CloseHandle(singleInstance);
		return 1;
	}

	ensureChildEnvironment();
	gRuntime.activityTick = lastInputTick();

	if (gRuntime.verbose && !gRuntime.quiet) {
		std::fwprintf(stderr, L"hypridle: loaded %zu listener(s) from %ls\n", gRuntime.config.listeners.size(),
		              configPath.c_str());
		std::fflush(stderr);
	}

	WNDCLASSW wc {};
	wc.lpfnWndProc = &windowProc;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.lpszClassName = L"RiceportHypridleWindow";
	RegisterClassW(&wc);

	HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance,
	                            nullptr);
	if (hwnd == nullptr) {
		if (singleInstance != nullptr) CloseHandle(singleInstance);
		return 1;
	}

	SetTimer(hwnd, 1, 200, nullptr);

	MSG msg {};
	while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
		TranslateMessage(&msg);
		DispatchMessageW(&msg);
	}

	KillTimer(hwnd, 1);
	DestroyWindow(hwnd);
	if (singleInstance != nullptr) CloseHandle(singleInstance);
	return 0;
}
