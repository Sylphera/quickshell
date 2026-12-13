// Minimal Windows replacement for ydotool (type, key, click) using Win32 SendInput.
// Supports Unicode typing (including emojis via UTF-16 surrogate pairs) and Linux
// evdev keycodes (for Caelestia clipboard auto-type and end-4 on-screen keyboard).

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <fcntl.h>
#include <fstream>
#include <io.h>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct WinKey {
	WORD vk = 0;
	bool extended = false;
};

std::optional<WinKey> evdevToWinKey(int code) {
	switch (code) {
	case 1: return WinKey {VK_ESCAPE, false};
	case 2: return WinKey {'1', false};
	case 3: return WinKey {'2', false};
	case 4: return WinKey {'3', false};
	case 5: return WinKey {'4', false};
	case 6: return WinKey {'5', false};
	case 7: return WinKey {'6', false};
	case 8: return WinKey {'7', false};
	case 9: return WinKey {'8', false};
	case 10: return WinKey {'9', false};
	case 11: return WinKey {'0', false};
	case 12: return WinKey {VK_OEM_MINUS, false};
	case 13: return WinKey {VK_OEM_PLUS, false};
	case 14: return WinKey {VK_BACK, false};
	case 15: return WinKey {VK_TAB, false};
	case 16: return WinKey {'Q', false};
	case 17: return WinKey {'W', false};
	case 18: return WinKey {'E', false};
	case 19: return WinKey {'R', false};
	case 20: return WinKey {'T', false};
	case 21: return WinKey {'Y', false};
	case 22: return WinKey {'U', false};
	case 23: return WinKey {'I', false};
	case 24: return WinKey {'O', false};
	case 25: return WinKey {'P', false};
	case 26: return WinKey {VK_OEM_4, false};
	case 27: return WinKey {VK_OEM_6, false};
	case 28: return WinKey {VK_RETURN, false};
	case 29: return WinKey {VK_LCONTROL, false};
	case 30: return WinKey {'A', false};
	case 31: return WinKey {'S', false};
	case 32: return WinKey {'D', false};
	case 33: return WinKey {'F', false};
	case 34: return WinKey {'G', false};
	case 35: return WinKey {'H', false};
	case 36: return WinKey {'J', false};
	case 37: return WinKey {'K', false};
	case 38: return WinKey {'L', false};
	case 39: return WinKey {VK_OEM_1, false};
	case 40: return WinKey {VK_OEM_7, false};
	case 41: return WinKey {VK_OEM_3, false};
	case 42: return WinKey {VK_LSHIFT, false};
	case 43: return WinKey {VK_OEM_5, false};
	case 44: return WinKey {'Z', false};
	case 45: return WinKey {'X', false};
	case 46: return WinKey {'C', false};
	case 47: return WinKey {'V', false};
	case 48: return WinKey {'B', false};
	case 49: return WinKey {'N', false};
	case 50: return WinKey {'M', false};
	case 51: return WinKey {VK_OEM_COMMA, false};
	case 52: return WinKey {VK_OEM_PERIOD, false};
	case 53: return WinKey {VK_OEM_2, false};
	case 54: return WinKey {VK_RSHIFT, true};
	case 55: return WinKey {VK_MULTIPLY, false};
	case 56: return WinKey {VK_LMENU, false};
	case 57: return WinKey {VK_SPACE, false};
	case 58: return WinKey {VK_CAPITAL, false};
	case 59: return WinKey {VK_F1, false};
	case 60: return WinKey {VK_F2, false};
	case 61: return WinKey {VK_F3, false};
	case 62: return WinKey {VK_F4, false};
	case 63: return WinKey {VK_F5, false};
	case 64: return WinKey {VK_F6, false};
	case 65: return WinKey {VK_F7, false};
	case 66: return WinKey {VK_F8, false};
	case 67: return WinKey {VK_F9, false};
	case 68: return WinKey {VK_F10, false};
	case 69: return WinKey {VK_NUMLOCK, true};
	case 70: return WinKey {VK_SCROLL, false};
	case 71: return WinKey {VK_NUMPAD7, false};
	case 72: return WinKey {VK_NUMPAD8, false};
	case 73: return WinKey {VK_NUMPAD9, false};
	case 74: return WinKey {VK_SUBTRACT, false};
	case 75: return WinKey {VK_NUMPAD4, false};
	case 76: return WinKey {VK_NUMPAD5, false};
	case 77: return WinKey {VK_NUMPAD6, false};
	case 78: return WinKey {VK_ADD, false};
	case 79: return WinKey {VK_NUMPAD1, false};
	case 80: return WinKey {VK_NUMPAD2, false};
	case 81: return WinKey {VK_NUMPAD3, false};
	case 82: return WinKey {VK_NUMPAD0, false};
	case 83: return WinKey {VK_DECIMAL, false};
	case 86: return WinKey {VK_OEM_102, false};
	case 87: return WinKey {VK_F11, false};
	case 88: return WinKey {VK_F12, false};
	case 96: return WinKey {VK_RETURN, true};
	case 97: return WinKey {VK_RCONTROL, true};
	case 98: return WinKey {VK_DIVIDE, true};
	case 99: return WinKey {VK_SNAPSHOT, true};
	case 100: return WinKey {VK_RMENU, true};
	case 102: return WinKey {VK_HOME, true};
	case 103: return WinKey {VK_UP, true};
	case 104: return WinKey {VK_PRIOR, true};
	case 105: return WinKey {VK_LEFT, true};
	case 106: return WinKey {VK_RIGHT, true};
	case 107: return WinKey {VK_END, true};
	case 108: return WinKey {VK_DOWN, true};
	case 109: return WinKey {VK_NEXT, true};
	case 110: return WinKey {VK_INSERT, true};
	case 111: return WinKey {VK_DELETE, true};
	case 113: return WinKey {VK_VOLUME_MUTE, true};
	case 114: return WinKey {VK_VOLUME_DOWN, true};
	case 115: return WinKey {VK_VOLUME_UP, true};
	case 119: return WinKey {VK_PAUSE, false};
	case 125: return WinKey {VK_LWIN, true};
	case 126: return WinKey {VK_RWIN, true};
	case 127: return WinKey {VK_APPS, true};
	case 163: return WinKey {VK_MEDIA_NEXT_TRACK, true};
	case 164: return WinKey {VK_MEDIA_PLAY_PAUSE, true};
	case 165: return WinKey {VK_MEDIA_PREV_TRACK, true};
	case 166: return WinKey {VK_MEDIA_STOP, true};
	default: return std::nullopt;
	}
}

void sendVirtualKey(WinKey key, bool down) {
	INPUT input {};
	input.type = INPUT_KEYBOARD;
	input.ki.wVk = key.vk;
	input.ki.wScan = static_cast<WORD>(MapVirtualKeyW(key.vk, MAPVK_VK_TO_VSC));
	input.ki.dwFlags = (key.extended ? KEYEVENTF_EXTENDEDKEY : 0) | (down ? 0 : KEYEVENTF_KEYUP);
	SendInput(1, &input, sizeof(input));
}

void sendUnicodeUnit(wchar_t ch, bool down) {
	INPUT input {};
	input.type = INPUT_KEYBOARD;
	input.ki.wScan = static_cast<WORD>(ch);
	input.ki.dwFlags = KEYEVENTF_UNICODE | (down ? 0 : KEYEVENTF_KEYUP);
	SendInput(1, &input, sizeof(input));
}

void sendUnicodePair(wchar_t high, wchar_t low, DWORD holdMs) {
	INPUT down[2] {};
	down[0].type = INPUT_KEYBOARD;
	down[0].ki.wScan = static_cast<WORD>(high);
	down[0].ki.dwFlags = KEYEVENTF_UNICODE;
	down[1].type = INPUT_KEYBOARD;
	down[1].ki.wScan = static_cast<WORD>(low);
	down[1].ki.dwFlags = KEYEVENTF_UNICODE;
	SendInput(2, down, sizeof(INPUT));

	if (holdMs > 0) Sleep(holdMs);

	INPUT up[2] {};
	up[0].type = INPUT_KEYBOARD;
	up[0].ki.wScan = static_cast<WORD>(high);
	up[0].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
	up[1].type = INPUT_KEYBOARD;
	up[1].ki.wScan = static_cast<WORD>(low);
	up[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
	SendInput(2, up, sizeof(INPUT));
}

std::wstring utf8ToWide(const std::string& bytes) {
	if (bytes.empty()) return {};
	const int needed = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
	if (needed <= 0) return {};
	std::wstring out(static_cast<size_t>(needed), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), out.data(), needed);
	return out;
}

std::wstring readUtf8File(const std::wstring& path) {
	if (path == L"-") {
		_setmode(_fileno(stdin), _O_BINARY);
		std::string buf;
		char chunk[4096];
		while (true) {
			const auto n = std::fread(chunk, 1, sizeof(chunk), stdin);
			if (n > 0) buf.append(chunk, n);
			if (n < sizeof(chunk)) break;
		}
		return utf8ToWide(buf);
	}
	std::ifstream file(path, std::ios::binary);
	if (!file) return {};
	std::ostringstream ss;
	ss << file.rdbuf();
	return utf8ToWide(ss.str());
}

void waitModifiersReleased() {
	for (int i = 0; i < 40; ++i) {
		const bool held = ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0)
		                  || ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0)
		                  || ((GetAsyncKeyState(VK_LWIN) & 0x8000) != 0)
		                  || ((GetAsyncKeyState(VK_RWIN) & 0x8000) != 0);
		if (!held) return;
		Sleep(10);
	}
}

int parseInt(std::wstring_view s, int fallback) {
	if (s.empty()) return fallback;
	wchar_t* end = nullptr;
	const long v = std::wcstol(std::wstring(s).c_str(), &end, 0);
	return (end && *end == L'\0') ? static_cast<int>(v) : fallback;
}

int cmdType(int argc, wchar_t** argv) {
	DWORD keyDelay = 12;
	DWORD keyHold = 0;
	std::wstring filePath;
	std::vector<std::wstring> parts;
	bool options = true;

	for (int i = 0; i < argc; ++i) {
		const std::wstring_view arg = argv[i];
		if (options && arg == L"--") {
			options = false;
		} else if (options && (arg == L"-d" || arg == L"--key-delay") && i + 1 < argc) {
			keyDelay = static_cast<DWORD>(std::max(0, parseInt(argv[++i], 12)));
		} else if (options && arg.starts_with(L"--key-delay=")) {
			keyDelay = static_cast<DWORD>(std::max(0, parseInt(arg.substr(12), 12)));
		} else if (options && (arg == L"-H" || arg == L"--key-hold") && i + 1 < argc) {
			keyHold = static_cast<DWORD>(std::max(0, parseInt(argv[++i], 0)));
		} else if (options && arg.starts_with(L"--key-hold=")) {
			keyHold = static_cast<DWORD>(std::max(0, parseInt(arg.substr(11), 0)));
		} else if (options && (arg == L"-f" || arg == L"--file") && i + 1 < argc) {
			filePath = argv[++i];
		} else if (options && arg.starts_with(L"--file=")) {
			filePath = std::wstring(arg.substr(7));
		} else if (options && (arg == L"-h" || arg == L"--help")) {
			std::puts("Usage: ydotool type [-d ms] [-H ms] [-f file|-] [text...]");
			return 0;
		} else {
			parts.emplace_back(arg);
		}
	}

	std::wstring text;
	if (!filePath.empty()) {
		text = readUtf8File(filePath);
	} else {
		for (size_t i = 0; i < parts.size(); ++i) {
			if (i > 0) text.push_back(L' ');
			text += parts[i];
		}
	}
	if (text.empty()) return 0;

	waitModifiersReleased();

	for (size_t i = 0; i < text.size(); ++i) {
		const wchar_t ch = text[i];
		if (ch == L'\r') {
			if (i + 1 < text.size() && text[i + 1] == L'\n') continue;
			sendVirtualKey({VK_RETURN, false}, true);
			if (keyHold > 0) Sleep(keyHold);
			sendVirtualKey({VK_RETURN, false}, false);
		} else if (ch == L'\n') {
			sendVirtualKey({VK_RETURN, false}, true);
			if (keyHold > 0) Sleep(keyHold);
			sendVirtualKey({VK_RETURN, false}, false);
		} else if (ch == L'\t') {
			sendVirtualKey({VK_TAB, false}, true);
			if (keyHold > 0) Sleep(keyHold);
			sendVirtualKey({VK_TAB, false}, false);
		} else if (ch >= 0xD800 && ch <= 0xDBFF && i + 1 < text.size() && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF) {
			sendUnicodePair(ch, text[++i], keyHold);
		} else {
			sendUnicodeUnit(ch, true);
			if (keyHold > 0) Sleep(keyHold);
			sendUnicodeUnit(ch, false);
		}
		if (keyDelay > 0 && i + 1 < text.size()) Sleep(keyDelay);
	}
	return 0;
}

int cmdKey(int argc, wchar_t** argv) {
	DWORD keyDelay = 12;
	DWORD keyHold = 0;
	std::vector<std::wstring> specs;

	for (int i = 0; i < argc; ++i) {
		const std::wstring_view arg = argv[i];
		if ((arg == L"-d" || arg == L"--key-delay") && i + 1 < argc) {
			keyDelay = static_cast<DWORD>(std::max(0, parseInt(argv[++i], 12)));
		} else if (arg.starts_with(L"--key-delay=")) {
			keyDelay = static_cast<DWORD>(std::max(0, parseInt(arg.substr(12), 12)));
		} else if ((arg == L"-H" || arg == L"--key-hold") && i + 1 < argc) {
			keyHold = static_cast<DWORD>(std::max(0, parseInt(argv[++i], 0)));
		} else if (arg.starts_with(L"--key-hold=")) {
			keyHold = static_cast<DWORD>(std::max(0, parseInt(arg.substr(11), 0)));
		} else if (arg == L"-h" || arg == L"--help") {
			std::puts("Usage: ydotool key [-d ms] [-H ms] <keycode:0|1>...");
			return 0;
		} else if (!arg.starts_with(L"-")) {
			specs.emplace_back(arg);
		}
	}

	const bool bulkRelease = specs.size() > 16;
	for (size_t i = 0; i < specs.size(); ++i) {
		const auto& spec = specs[i];
		const auto colon = spec.find(L':');
		const int code = parseInt(colon == std::wstring::npos ? spec : spec.substr(0, colon), -1);
		const auto mapped = evdevToWinKey(code);
		if (!mapped) continue;

		if (colon == std::wstring::npos) {
			sendVirtualKey(*mapped, true);
			if (keyHold > 0) Sleep(keyHold);
			sendVirtualKey(*mapped, false);
		} else {
			const int state = parseInt(spec.substr(colon + 1), -1);
			if (state == 1) {
				sendVirtualKey(*mapped, true);
			} else if (state == 0) {
				if (bulkRelease && (GetAsyncKeyState(mapped->vk) & 0x8000) == 0) continue;
				sendVirtualKey(*mapped, false);
			}
		}
		if (keyDelay > 0 && i + 1 < specs.size()) Sleep(keyDelay);
	}
	return 0;
}

int cmdClick(int argc, wchar_t** argv) {
	for (int i = 0; i < argc; ++i) {
		const std::wstring_view arg = argv[i];
		if (arg.starts_with(L"-")) continue;
		const int code = parseInt(arg, -1);
		if (code < 0) continue;
		const int button = code & 0x07;
		const bool down = (code & 0x40) != 0;
		const bool up = (code & 0x80) != 0;
		DWORD downFlag = 0;
		DWORD upFlag = 0;
		if (button == 0) {
			downFlag = MOUSEEVENTF_LEFTDOWN;
			upFlag = MOUSEEVENTF_LEFTUP;
		} else if (button == 1) {
			downFlag = MOUSEEVENTF_RIGHTDOWN;
			upFlag = MOUSEEVENTF_RIGHTUP;
		} else if (button == 2) {
			downFlag = MOUSEEVENTF_MIDDLEDOWN;
			upFlag = MOUSEEVENTF_MIDDLEUP;
		} else {
			continue;
		}
		if (down) {
			INPUT in {};
			in.type = INPUT_MOUSE;
			in.mi.dwFlags = downFlag;
			SendInput(1, &in, sizeof(in));
		}
		if (up) {
			INPUT in {};
			in.type = INPUT_MOUSE;
			in.mi.dwFlags = upFlag;
			SendInput(1, &in, sizeof(in));
		}
	}
	return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
	if (argc < 2) {
		std::puts("Usage: ydotool <type|key|click> [options...]");
		return 1;
	}
	const std::wstring_view cmd = argv[1];
	if (cmd == L"-h" || cmd == L"--help" || cmd == L"help") {
		std::puts("Usage: ydotool <type|key|click> [options...]");
		return 0;
	}
	if (cmd == L"-v" || cmd == L"--version") {
		std::puts("ydotool 1.0.4 (Riceport port)");
		return 0;
	}
	if (cmd == L"type") return cmdType(argc - 2, argv + 2);
	if (cmd == L"key") return cmdKey(argc - 2, argv + 2);
	if (cmd == L"click") return cmdClick(argc - 2, argv + 2);
	std::fwprintf(stderr, L"ydotool: unknown command '%ls'\n", argv[1]);
	return 1;
}
