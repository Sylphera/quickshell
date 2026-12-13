set(QS_AUTOSTART_NAME "illogical-impulse" CACHE STRING "Run key value and scheduled task prefix Autostart uses to start the shell itself")
set(QS_AUTOSTART_DESCRIPTION "Starts illogical-impulse (ii-windows) when you sign in." CACHE STRING "Description of the scheduled task that starts the shell itself")
set(QS_AUTOSTART_ARGS "-n -c ii" CACHE STRING "Arguments the shell's own startup entry passes to qsw.exe (empty: the config that turned it on)")
set(RICEPORT_HELPER_TASK_PREFIX "${QS_AUTOSTART_NAME}" CACHE STRING "" FORCE)
set(RICEPORT_WM_SOURCE_DIR "${PROJECT_SOURCE_DIR}/external/riceport-wm" CACHE PATH "riceport-wm checkout that provides the window layout engine and riceport-wm.exe")
if (NOT EXISTS "${RICEPORT_WM_SOURCE_DIR}/CMakeLists.txt")
	message(FATAL_ERROR "riceport-wm not found at ${RICEPORT_WM_SOURCE_DIR}: run git submodule update --init or set RICEPORT_WM_SOURCE_DIR")
endif()
set(RICEPORT_WINDOW_MANAGER_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory("${RICEPORT_WM_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/riceport-wm")
include_directories("${RICEPORT_WM_SOURCE_DIR}/src")
set_target_properties(riceport-wm riceport-window-helper riceport-window-park PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
if (TARGET riceport-dwm-clip)
	set_target_properties(riceport-dwm-clip riceport-dwm-clip-host riceport-dwm-clip-geometry-test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
endif()
install(TARGETS riceport-wm RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

qt_add_library(quickshell-windows STATIC
	startup_gate.cpp
	shell_bridge_impl.cpp
	wm_mirror.cpp
	wm_link.cpp
	wm_provider.cpp
	appbar.cpp
	input_mask.cpp
	panel_window.cpp
	panel_animation.cpp
	panel_effects.cpp
	layer_rules.cpp
	blur.cpp
	blur_shapes.cpp
	hotkeys.cpp
	focus_grab.cpp
	screen_zoom.cpp
	cursor_image.cpp
	system_swipe.cpp
	native_corners.cpp
	taskbar.cpp
	capture.cpp
	desktop_host.cpp
	desktop_drop.cpp
	desktopentry_backend.cpp
	appicon.cpp
	system/session.cpp
	system/keyboard.cpp
	system/input.cpp
	system/gamma.cpp
	system/browser_policies.cpp
	system/terminal_theme.cpp
	system/registry_util.cpp
	recorder/recording.cpp
	recorder/region_capture.cpp
	recorder/mp4_writer.cpp
	recorder/audio_capture.cpp
	recorder/audio_dsp.cpp
)

qt_add_qml_module(quickshell-windows
	URI Quickshell.Windows
	VERSION 0.1
	DEPENDENCIES QtQuick
)

qs_add_module_deps_light(quickshell-windows URIS Quickshell)

install_qml_module(quickshell-windows)

qt_add_resources(quickshell-windows "windows-panel-effects"
	PREFIX "/Quickshell/Windows"
	FILES shaders/panel_effect.frag.qsb
)


target_include_directories(quickshell-windows PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}/system
	${CMAKE_CURRENT_SOURCE_DIR}/image
	${CMAKE_CURRENT_BINARY_DIR}
)

add_subdirectory(wayland)
add_subdirectory(services)
add_subdirectory(compat)
add_subdirectory(hyprland)
add_subdirectory(bluetooth)
add_subdirectory(network)
add_subdirectory(third_party/material_color)
add_subdirectory(third_party/rgbcx)

if (CRASH_HANDLER)
	add_subdirectory(crash)
endif()

add_library(quickshell-windows-init OBJECT init.cpp main_stall.cpp media_device_share.cpp animation_timing.cpp partial_present.cpp panel_backdrop.cpp linux_standardpaths.cpp plugin_paths.cpp image/ktx_image_plugin.cpp)

target_link_libraries(quickshell-windows PRIVATE
	Riceport::WindowPlatform
	Riceport::Runtime
	Riceport::State
	Qt::Quick
	Qt::QuickPrivate
	Qt::Network
	quickshell-windows-services
	user32
	shell32
	dwmapi
	dcomp
	d3dcompiler
	magnification
	gdi32
	advapi32
	bcrypt
	secur32
	powrprof
	winmm
	wtsapi32
	dxva2
	hid
	pdh
	wbemuuid
	ole32
	oleaut32
	uuid
	windowsapp
	runtimeobject
	d3d11
	dxgi
	wlanapi
	iphlpapi
	netapi32
	rasapi32
	CoreMessaging
	material-color
	mfplat
	mfreadwrite
	mfuuid
	delayimp
	riceport-ipc
	quickshell-build
)
target_link_libraries(quickshell-windows-init PRIVATE Qt::Quick Qt::QuickPrivate Qt::GuiPrivate Qt::Qml riceport-runtime rgbcx d3d11 dxgi d3dcompiler dbghelp)
set_source_files_properties(animation_timing.cpp image/ktx_image_plugin.cpp PROPERTIES COMPILE_DEFINITIONS QT_STATICPLUGIN)

qs_module_pch(quickshell-windows SET large)

target_link_libraries(quickshell PRIVATE quickshell-windowsplugin quickshell-windows-init)

set(QS_WINDOWS_DELAYLOAD
	mfplat
	mfreadwrite
	dxva2
	pdh
	winmm
	CoreMessaging
	wlanapi
	iphlpapi
	netapi32
	rasapi32
	version
	powrprof
	d3d11
	dxgi
)

foreach(exe quickshell quickshell-gui)
	if (TARGET ${exe})
		foreach(dll ${QS_WINDOWS_DELAYLOAD})
			target_link_options(${exe} PRIVATE /DELAYLOAD:${dll}.dll)
		endforeach()
	endif()
endforeach()

