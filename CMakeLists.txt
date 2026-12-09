cmake_minimum_required(VERSION 3.21)
project(photolab LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Concurrent Gui Network Qml Quick QuickControls2 DBus Test)
find_package(PkgConfig REQUIRED)
pkg_check_modules(LibRaw REQUIRED IMPORTED_TARGET libraw)
pkg_check_modules(LibAvif REQUIRED IMPORTED_TARGET libavif>=1.3)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
file(GLOB photolab_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM photolab_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
add_library(photolab_core STATIC ${photolab_sources})
target_include_directories(photolab_core PUBLIC src)
target_link_libraries(photolab_core PUBLIC
  Qt6::Core Qt6::Concurrent Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::DBus PkgConfig::LibRaw PkgConfig::LibAvif)
target_compile_options(photolab_core PUBLIC -Wall -Wextra)

add_executable(photolab src/main.cpp src/resources.qrc)
target_link_libraries(photolab PRIVATE photolab_core)

# The tests load the real Main.qml, so they carry the resources too.
enable_testing()
add_executable(photolab_tests tests/photolab_tests.cpp src/resources.qrc)
target_link_libraries(photolab_tests PRIVATE photolab_core Qt6::Test)
add_test(NAME photolab_tests COMMAND photolab_tests)
set_tests_properties(photolab_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(TARGETS photolab RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES share/photolab.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/photolab.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/photolab)
