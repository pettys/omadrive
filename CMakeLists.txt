cmake_minimum_required(VERSION 3.21)
project(omadrive LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Sql Qml Quick QuickControls2 DBus Test)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
file(GLOB omadrive_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM omadrive_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
add_library(omadrive_core STATIC ${omadrive_sources})
target_include_directories(omadrive_core PUBLIC src)
target_link_libraries(omadrive_core PUBLIC
  Qt6::Core Qt6::Gui Qt6::Network Qt6::Sql Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::DBus)
target_compile_options(omadrive_core PUBLIC -Wall -Wextra)

add_executable(omadrive src/main.cpp src/resources.qrc)
target_link_libraries(omadrive PRIVATE omadrive_core)

# The tests load the real Main.qml, so they carry the resources too.
enable_testing()
add_executable(omadrive_tests tests/omadrive_tests.cpp src/resources.qrc)
target_link_libraries(omadrive_tests PRIVATE omadrive_core Qt6::Test)
add_test(NAME omadrive_tests COMMAND omadrive_tests)
set_tests_properties(omadrive_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(TARGETS omadrive RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES share/omadrive.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/omadrive.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/omadrive)

# Syncing in the background from login: a systemd user service, enabled with
# `systemctl --user enable --now omadrive`. systemd looks for user units under
# share/ as well as lib/, so one place serves ~/.local and /usr.
# Written at install time: `cmake --install --prefix` picks where the binary
# goes after configuring, and the unit has to point there.
install(CODE "
  set(OMADRIVE_BINDIR \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_BINDIR}\")
  configure_file(\"${CMAKE_SOURCE_DIR}/share/omadrive.service.in\" \"${CMAKE_BINARY_DIR}/omadrive.service\" @ONLY)
")
install(FILES ${CMAKE_BINARY_DIR}/omadrive.service DESTINATION ${CMAKE_INSTALL_DATADIR}/systemd/user)

# The Omarchy bar widget, linked into ~/.config/omarchy/plugins/omadrive.
install(DIRECTORY share/omarchy-plugin/ DESTINATION ${CMAKE_INSTALL_DATADIR}/omadrive/omarchy-plugin)
