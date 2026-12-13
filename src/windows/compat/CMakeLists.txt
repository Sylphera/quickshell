add_executable(nmcli nmcli.cpp)
set_target_properties(nmcli PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(nmcli PRIVATE cxx_std_20)
target_compile_definitions(nmcli PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(nmcli PRIVATE iphlpapi ole32 uuid wlanapi ws2_32)

add_executable(xdg-open xdg_open.cpp)
set_target_properties(xdg-open PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(xdg-open PRIVATE cxx_std_20)
target_compile_definitions(xdg-open PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(xdg-open PRIVATE shell32 shlwapi)

add_executable(pidof pidof.cpp)
set_target_properties(pidof PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(pidof PRIVATE cxx_std_20)
install(TARGETS pidof RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

add_executable(pkill pkill.cpp)
set_target_properties(pkill PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(pkill PRIVATE cxx_std_20)
target_compile_definitions(pkill PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
add_custom_command(TARGET pkill POST_BUILD
	COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:pkill>" "${CMAKE_BINARY_DIR}/killall.exe"
)
install(TARGETS pkill RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES "${CMAKE_BINARY_DIR}/killall.exe" DESTINATION ${CMAKE_INSTALL_BINDIR})

add_executable(sass sass.cpp)
set_target_properties(sass PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(sass PRIVATE cxx_std_20)
install(TARGETS sass RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

add_executable(sudo sudo.cpp)
set_target_properties(sudo PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(sudo PRIVATE cxx_std_20)
install(TARGETS sudo RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

add_executable(dconf dconf.cpp)
set_target_properties(dconf PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(dconf PRIVATE cxx_std_20)
install(TARGETS dconf RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

add_executable(lspci lspci.cpp)
set_target_properties(lspci PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(lspci PRIVATE cxx_std_20)
target_link_libraries(lspci PRIVATE setupapi)
install(TARGETS lspci RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

qt_add_executable(grim grim.cpp ../capture.cpp ../capture.hpp)
set_target_properties(grim PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(grim PRIVATE cxx_std_20)
target_link_libraries(grim PRIVATE Qt::Gui Riceport::WindowPlatform d3d11 dxgi windowsapp runtimeobject)
install(TARGETS grim RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

qt_add_executable(gpu-screen-recorder
	gpu_screen_recorder.cpp
	../recorder/recording.cpp
	../recorder/region_capture.cpp
	../recorder/mp4_writer.cpp
	../recorder/audio_capture.cpp
	../recorder/audio_dsp.cpp
	../system/registry_util.cpp
	../cursor_image.cpp
	../screen_zoom.cpp
)
set_target_properties(gpu-screen-recorder PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(gpu-screen-recorder PRIVATE cxx_std_20)
target_link_libraries(gpu-screen-recorder PRIVATE
	Qt::Gui Riceport::WindowPlatform advapi32 d3d11 d3dcompiler dcomp dwmapi dxgi gdi32 magnification
	mf mfplat mfreadwrite mfuuid ole32 runtimeobject user32 uuid windowsapp winmm
)
install(TARGETS gpu-screen-recorder RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

add_executable(wf-recorder wf_recorder.cpp)
set_target_properties(wf-recorder PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(wf-recorder PRIVATE cxx_std_20)
target_compile_definitions(wf-recorder PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
install(TARGETS wf-recorder RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

add_executable(riceport-session session.cpp)
set_target_properties(riceport-session PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(riceport-session PRIVATE cxx_std_20)
target_compile_definitions(riceport-session PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(riceport-session PRIVATE advapi32 bcrypt powrprof shell32 user32)
foreach(tool systemctl loginctl reboot poweroff passwd Hyprland)
	add_custom_command(TARGET riceport-session POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:riceport-session>" "${CMAKE_BINARY_DIR}/${tool}.exe"
	)
endforeach()

add_executable(wpctl wpctl.cpp)
set_target_properties(wpctl PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(wpctl PRIVATE cxx_std_20)
target_compile_definitions(wpctl PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(wpctl PRIVATE ole32)
install(TARGETS wpctl RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

add_executable(pactl pactl.cpp)
set_target_properties(pactl PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(pactl PRIVATE cxx_std_20)
target_compile_definitions(pactl PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(pactl PRIVATE ole32)
install(TARGETS pactl RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

qt_add_executable(hyprpicker hyprpicker.cpp ../capture.cpp ../capture.hpp)
set_target_properties(hyprpicker PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(hyprpicker PRIVATE cxx_std_20)
target_link_libraries(hyprpicker PRIVATE Qt::Widgets Riceport::WindowPlatform d3d11 dxgi windowsapp runtimeobject)
install(TARGETS hyprpicker RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

qt_add_executable(slurp slurp.cpp)
set_target_properties(slurp PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(slurp PRIVATE cxx_std_20)
target_link_libraries(slurp PRIVATE Qt::Widgets)
install(TARGETS slurp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

qt_add_executable(fuzzel fuzzel.cpp)
set_target_properties(fuzzel PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(fuzzel PRIVATE cxx_std_20)
target_link_libraries(fuzzel PRIVATE Qt::Widgets Riceport::WindowPlatform user32)
install(TARGETS fuzzel RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

add_executable(ydotool ydotool.cpp)
set_target_properties(ydotool PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(ydotool PRIVATE cxx_std_20)
target_compile_definitions(ydotool PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(ydotool PRIVATE user32)
install(TARGETS ydotool RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

add_executable(hypridle hypridle.cpp)
set_target_properties(hypridle PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(hypridle PRIVATE cxx_std_20)
target_compile_definitions(hypridle PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(hypridle PRIVATE powrprof user32)
install(TARGETS hypridle RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

find_package(Qt6 REQUIRED COMPONENTS DBus)
qt_add_executable(riceport-logind WIN32 logind.cpp)
set_target_properties(riceport-logind PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(riceport-logind PRIVATE cxx_std_20)
target_compile_definitions(riceport-logind PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(riceport-logind PRIVATE Qt::Core Qt::DBus advapi32 powrprof user32)
install(TARGETS riceport-logind RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

set(RICEPORT_APP_ALIASES
	foot kitty ghostty alacritty wezterm konsole kgx gnome-terminal gnome-console ptyxis xfce4-terminal lxterminal
	terminator tilix st urxvt uxterm xterm
	dolphin nautilus nemo thunar pcmanfm pcmanfm-qt caja
	google-chrome-stable google-chrome zen-browser firefox firefox-esr brave brave-browser chromium chromium-browser
	microsoft-edge-stable opera vivaldi vivaldi-stable librewolf floorp waterfox
	kate kwrite gnome-text-editor gedit mousepad xed pluma featherpad leafpad l3afpad
	plasma-systemmonitor gnome-system-monitor ksysguard missioncenter resources lxtask xfce4-taskmanager
	mpv vlc celluloid haruna totem smplayer mplayer
	discord spotify todoist whatsapp feishin obsidian steam telegram-desktop
)
add_executable(riceport-app-alias app_alias.cpp)
set_target_properties(riceport-app-alias PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/app-aliases")
target_compile_features(riceport-app-alias PRIVATE cxx_std_20)
target_compile_definitions(riceport-app-alias PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(riceport-app-alias PRIVATE ole32 shell32 shlwapi)
foreach(alias IN LISTS RICEPORT_APP_ALIASES)
	add_custom_command(TARGET riceport-app-alias POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:riceport-app-alias>" "${CMAKE_BINARY_DIR}/app-aliases/${alias}.exe"
	)
endforeach()

# Windows builds of Linux tools that look for their files in the Windows profile; see home_bridge.cpp.
set(RICEPORT_HOME_BRIDGES starship fastfetch)
add_executable(riceport-home-bridge home_bridge.cpp)
set_target_properties(riceport-home-bridge PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/app-aliases")
target_compile_features(riceport-home-bridge PRIVATE cxx_std_20)
target_compile_definitions(riceport-home-bridge PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(riceport-home-bridge PRIVATE ole32 shell32 shlwapi)
foreach(bridge IN LISTS RICEPORT_HOME_BRIDGES)
	add_custom_command(TARGET riceport-home-bridge POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:riceport-home-bridge>" "${CMAKE_BINARY_DIR}/app-aliases/${bridge}.exe"
	)
endforeach()

configure_file(riceport-dot-terminal.ps1 "${CMAKE_BINARY_DIR}/riceport-dot-terminal.ps1" COPYONLY)
configure_file(matugen "${CMAKE_BINARY_DIR}/matugen" @ONLY NEWLINE_STYLE UNIX)
configure_file(gsettings "${CMAKE_BINARY_DIR}/gsettings" @ONLY NEWLINE_STYLE UNIX)
configure_file(riceport-dot-components "${CMAKE_BINARY_DIR}/riceport-dot-components" @ONLY NEWLINE_STYLE UNIX)
configure_file(riceport-dot-components.py "${CMAKE_BINARY_DIR}/riceport-dot-components.py" @ONLY NEWLINE_STYLE UNIX)
configure_file(sitecustomize.py "${CMAKE_BINARY_DIR}/sitecustomize.py" @ONLY NEWLINE_STYLE UNIX)
configure_file(fcntl.py "${CMAKE_BINARY_DIR}/fcntl.py" @ONLY NEWLINE_STYLE UNIX)

qt_add_executable(cliphist clipboard_cli.cpp)
set_target_properties(cliphist PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(cliphist PRIVATE cxx_std_20)
target_compile_definitions(cliphist PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(cliphist PRIVATE Qt::Gui ole32)
add_custom_command(TARGET cliphist POST_BUILD
	COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:cliphist>" "${CMAKE_BINARY_DIR}/wl-copy.exe"
	COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:cliphist>" "${CMAKE_BINARY_DIR}/wl-paste.exe"
)

qt_add_executable(ddcutil ddcutil.cpp)
set_target_properties(ddcutil PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(ddcutil PRIVATE cxx_std_20)
target_link_libraries(ddcutil PRIVATE Qt::Gui Riceport::WindowPlatform dxva2)
add_custom_command(TARGET ddcutil POST_BUILD
	COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:ddcutil>" "${CMAKE_BINARY_DIR}/brightnessctl.exe"
)

add_executable(playerctl playerctl.cpp)
set_target_properties(playerctl PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_compile_features(playerctl PRIVATE cxx_std_20)
target_compile_definitions(playerctl PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(playerctl PRIVATE windowsapp runtimeobject)
install(TARGETS playerctl RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
