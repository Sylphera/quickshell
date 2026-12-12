#include "media_device_share.hpp"

#include <cstring>
#include <map>
#include <mutex>
#include <tuple>

#include <qloggingcategory.h>
#include <qt_windows.h>

#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

namespace qs::windows {

namespace {

Q_LOGGING_CATEGORY(logMediaDevice, "quickshell.windows.mediadevice", QtInfoMsg);

using Microsoft::WRL::ComPtr;

using CreateDevice = HRESULT(WINAPI*)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT,
                                      ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
using GetProc = FARPROC(WINAPI*)(HMODULE, LPCSTR);

GetProc gRealGetProc = nullptr;
CreateDevice gRealCreate = nullptr;

struct Kept {
	ComPtr<ID3D11Device> device;
	D3D_FEATURE_LEVEL level {};
};

std::mutex gMutex;
// By adapter, driver type and creation flags: a device asked for with others is not this one.
std::map<std::tuple<LONG, DWORD, int, UINT>, Kept> gKept;
int gReused = 0;

std::tuple<LONG, DWORD, int, UINT> keyOf(IDXGIAdapter* adapter, D3D_DRIVER_TYPE type, UINT flags) {
	DXGI_ADAPTER_DESC description {};
	if (adapter != nullptr) adapter->GetDesc(&description);
	return {description.AdapterLuid.HighPart, description.AdapterLuid.LowPart, static_cast<int>(type), flags};
}

HRESULT WINAPI sharedCreate(IDXGIAdapter* adapter, D3D_DRIVER_TYPE type, HMODULE software, UINT flags, const D3D_FEATURE_LEVEL* levels,
                            UINT levelCount, UINT sdk, ID3D11Device** device, D3D_FEATURE_LEVEL* level, ID3D11DeviceContext** context) {
	// Only whole requests are kept: one that wants no device back is a probe.
	if (device == nullptr || software != nullptr)
		return gRealCreate(adapter, type, software, flags, levels, levelCount, sdk, device, level, context);
	const auto key = keyOf(adapter, type, flags);
	auto lock = std::lock_guard(gMutex);
	auto found = gKept.find(key);
	if (found != gKept.end() && found->second.device->GetDeviceRemovedReason() != S_OK) {
		qCInfo(logMediaDevice) << "The shared decoder device was lost; making another";
		gKept.erase(found);
		found = gKept.end();
	}
	if (found == gKept.end()) {
		Kept kept;
		const auto result = gRealCreate(adapter, type, software, flags, levels, levelCount, sdk, kept.device.GetAddressOf(), &kept.level, nullptr);
		if (FAILED(result)) return result;
		// Several decoders may use it at once, each with its own lock: the device itself must serialize them.
		ComPtr<ID3D10Multithread> threads;
		if (SUCCEEDED(kept.device.As(&threads))) threads->SetMultithreadProtected(TRUE);
		found = gKept.emplace(key, std::move(kept)).first;
		qCInfo(logMediaDevice) << "Decoder device made, kept for every video from now on; flags" << Qt::hex << flags;
	} else if (++gReused % 50 == 1) {
		qCDebug(logMediaDevice) << "Decoder device reused" << gReused << "times";
	}
	*device = found->second.device.Get();
	(*device)->AddRef();
	if (level != nullptr) *level = found->second.level;
	if (context != nullptr) (*device)->GetImmediateContext(context);
	return S_OK;
}

FARPROC WINAPI sharedGetProc(HMODULE module, LPCSTR name) {
	auto* found = gRealGetProc(module, name);
	// By ordinal: the high word is zero.
	if (found == nullptr || (reinterpret_cast<ULONG_PTR>(name) >> 16) == 0 || std::strcmp(name, "D3D11CreateDevice") != 0) return found;
	if (gRealCreate == nullptr) gRealCreate = reinterpret_cast<CreateDevice>(found);
	return reinterpret_cast<FARPROC>(&sharedCreate);
}

// FFmpeg loads d3d11.dll itself and looks D3D11CreateDevice up by name: its import of GetProcAddress is turned to ours.
bool patchImports(HMODULE module) {
	auto* base = reinterpret_cast<BYTE*>(module);
	const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
	if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
	const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
	const auto& directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
	if (directory.VirtualAddress == 0) return false;
	for (const auto* import = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + directory.VirtualAddress); import->Name != 0; ++import) {
		if (_stricmp(reinterpret_cast<const char*>(base + import->Name), "KERNEL32.dll") != 0 || import->OriginalFirstThunk == 0) continue;
		const auto* names = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + import->OriginalFirstThunk);
		auto* entries = reinterpret_cast<IMAGE_THUNK_DATA*>(base + import->FirstThunk);
		for (; names->u1.AddressOfData != 0; ++names, ++entries) {
			if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
			const auto* byName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
			if (std::strcmp(reinterpret_cast<const char*>(byName->Name), "GetProcAddress") != 0) continue;
			DWORD old = 0;
			if (VirtualProtect(&entries->u1.Function, sizeof(entries->u1.Function), PAGE_READWRITE, &old) == FALSE) return false;
			if (gRealGetProc == nullptr) gRealGetProc = reinterpret_cast<GetProc>(entries->u1.Function);
			entries->u1.Function = reinterpret_cast<ULONG_PTR>(&sharedGetProc);
			VirtualProtect(&entries->u1.Function, sizeof(entries->u1.Function), old, &old);
			return true;
		}
	}
	return false;
}

struct UnicodeString {
	USHORT length;
	USHORT maximum;
	PWSTR buffer;
};
struct DllLoaded {
	ULONG flags;
	const UnicodeString* fullName;
	const UnicodeString* baseName;
	PVOID base;
	ULONG size;
};
using Notification = VOID(CALLBACK*)(ULONG reason, const DllLoaded* data, PVOID context);
using RegisterNotification = LONG(NTAPI*)(ULONG flags, Notification callback, PVOID context, PVOID* cookie);

bool isAvutil(const wchar_t* name, size_t length) {
	return length >= 7 && _wcsnicmp(name, L"avutil-", 7) == 0;
}

// Under the loader lock: nothing here loads anything.
VOID CALLBACK loaded(ULONG reason, const DllLoaded* data, PVOID /*context*/) {
	if (reason != 1 || data == nullptr || data->baseName == nullptr) return;
	if (!isAvutil(data->baseName->buffer, data->baseName->length / sizeof(wchar_t))) return;
	patchImports(static_cast<HMODULE>(data->base));
}

} // namespace

void shareMediaDecoderDevice() {
	static auto started = false;
	if (started || qEnvironmentVariableIsSet("QS_WINDOWS_SHARED_DECODER") && qEnvironmentVariableIntValue("QS_WINDOWS_SHARED_DECODER") == 0)
		return;
	started = true;
	auto* ntdll = GetModuleHandleW(L"ntdll.dll");
	auto registerNotification = ntdll != nullptr ? reinterpret_cast<RegisterNotification>(GetProcAddress(ntdll, "LdrRegisterDllNotification")) : nullptr;
	PVOID cookie = nullptr;
	if (registerNotification == nullptr || registerNotification(0, &loaded, nullptr, &cookie) != 0) {
		qCWarning(logMediaDevice) << "Cannot watch for FFmpeg loading; each video makes its own decoder device";
		return;
	}
	// Already there: patched now.
	for (const auto* name: {L"avutil-59.dll", L"avutil-60.dll", L"avutil-58.dll"})
		if (auto* module = GetModuleHandleW(name)) patchImports(module);
}

} // namespace qs::windows
