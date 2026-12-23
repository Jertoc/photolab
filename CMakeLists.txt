cmake_minimum_required(VERSION 3.21)
project(photolab LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Concurrent Gui Network Qml Quick QuickControls2 QuickTest DBus Sql Test)
find_package(PkgConfig REQUIRED)
pkg_check_modules(LibRaw REQUIRED IMPORTED_TARGET libraw)
pkg_check_modules(LibAvif REQUIRED IMPORTED_TARGET libavif>=1.3)
pkg_check_modules(LibJxl REQUIRED IMPORTED_TARGET libjxl>=0.10 libjxl_threads>=0.10)
pkg_check_modules(Exiv2 REQUIRED IMPORTED_TARGET exiv2>=0.28)
# DNG export writes the RAW data with libtiff (issue #131); tests also decode TIFF exports with it.
pkg_check_modules(LibTiff REQUIRED IMPORTED_TARGET libtiff-4)
# Lens profiles (issue #18): Lensfun's library and the system's copy of its database.
pkg_check_modules(Lensfun REQUIRED IMPORTED_TARGET lensfun)
# Automatic masks (issue #23) run models with ONNX Runtime on the CPU (onnxruntime-cpu on Arch).
pkg_check_modules(OnnxRuntime REQUIRED IMPORTED_TARGET libonnxruntime)
# Upright (issue #241) finds lines with OpenCV's core and imgproc (opencv on Arch). Its CMake package,
# not pkg-config, so OpenCV 4 and 5 are both found.
find_package(OpenCV REQUIRED COMPONENTS core imgproc)

add_compile_options(-Wall -Wextra)

add_library(photolab_imaging STATIC
  src/imaging/watermark.cpp
  src/imaging/develop.cpp
  src/imaging/masks.cpp
  src/imaging/automask.cpp
  src/imaging/retouch.cpp
  src/imaging/spotview.cpp
  src/imaging/curves.cpp
  src/imaging/autotone.cpp
  src/imaging/editfields.cpp
  src/imaging/perspective.cpp
  src/imaging/upright.cpp
  src/imaging/effects.cpp
  src/imaging/detail.cpp
  src/imaging/lens.cpp
  src/imaging/calibration.cpp
  src/imaging/lensblur.cpp
  src/imaging/lensprofile.cpp
  src/imaging/defringe.cpp
  src/imaging/scopes.cpp
  src/imaging/bands.cpp
  src/imaging/photo_io.cpp
  src/imaging/rawdng.cpp
  src/imaging/cameraprofile.cpp
  src/imaging/cubelut.cpp)
target_include_directories(photolab_imaging PUBLIC src)
target_link_libraries(photolab_imaging PUBLIC Qt6::Gui
  PRIVATE PkgConfig::LibRaw PkgConfig::LibAvif PkgConfig::LibJxl PkgConfig::LibTiff PkgConfig::Lensfun PkgConfig::OnnxRuntime
          opencv_core opencv_imgproc)

# Exiv2 stays private: the metadata interface uses Qt types only.
add_library(photolab_metadata STATIC src/metadata/metadata.cpp)
target_include_directories(photolab_metadata PUBLIC src)
target_link_libraries(photolab_metadata PUBLIC Qt6::Core PRIVATE PkgConfig::Exiv2)

add_library(photolab_editor STATIC
  src/editor/backend.cpp
  src/editor/catalogsession.cpp
  src/editor/catalogsettings.cpp
  src/editor/collections.cpp
  src/editor/editsession.cpp
  src/editor/maskedit.cpp
  src/editor/automasks.cpp
  src/editor/retouchedit.cpp
  src/editor/sideview.cpp
  src/editor/storedpreview.cpp
  src/editor/exportfile.cpp
  src/editor/batchexport.cpp
  src/editor/exportname.cpp
  src/editor/exportpresets.cpp
  src/editor/editpresets.cpp
  src/editor/fingerprintcache.cpp
  src/editor/importcontroller.cpp
  src/editor/importcopy.cpp
  src/editor/importplan.cpp
  src/editor/watchfolders.cpp
  src/editor/metadatacontroller.cpp
  src/editor/metadatapresets.cpp
  src/editor/sidecarimport.cpp
  src/editor/sidecarwrite.cpp
  src/editor/offlineoriginals.cpp
  src/editor/offlinepreview.cpp
  src/editor/originalcheck.cpp
  src/editor/photofiles.cpp
  src/editor/photolibrary.cpp
  src/editor/photolistmodel.cpp
  src/editor/thumbnailcache.cpp
  src/editor/catalog.cpp
  src/editor/profilestore.cpp
  src/editor/cameraprofiles.cpp
  src/editor/lookstore.cpp
  src/editor/looks.cpp
  src/editor/filepicker.h)
target_include_directories(photolab_editor PUBLIC src)
target_link_libraries(photolab_editor PUBLIC photolab_imaging photolab_metadata PRIVATE Qt6::Concurrent Qt6::Sql)

add_library(photolab_platform STATIC
  src/platform/designtokens.cpp
  src/platform/portalfilepicker.cpp
  src/platform/theme.cpp
  src/platform/uisettings.cpp
  src/platform/workspacelayout.cpp
)
target_include_directories(photolab_platform PUBLIC src)
target_link_libraries(photolab_platform PUBLIC photolab_editor Qt6::Gui Qt6::Network PRIVATE Qt6::DBus)

# The commit is read on every build, not only at configure time, so
# `photolab --version` names the commit the executable was built from.
set(buildinfo_dir ${CMAKE_CURRENT_BINARY_DIR}/generated)
add_custom_target(photolab_buildinfo
  COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR} -DOUTPUT=${buildinfo_dir}/buildinfo.h
          -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildInfo.cmake
  BYPRODUCTS ${buildinfo_dir}/buildinfo.h
  VERBATIM)

add_executable(photolab src/app/main.cpp src/app/cli.cpp src/resources.qrc)
add_dependencies(photolab photolab_buildinfo)
target_include_directories(photolab PRIVATE ${buildinfo_dir})
target_link_libraries(photolab PRIVATE photolab_editor photolab_platform Qt6::QuickControls2)

# One test executable per area, each runnable alone, for example
# `build/photolab_catalog_tests backsUpAndRestoresTheCatalog`. The tests load
# the real Main.qml, so the shared support library carries the resources too.
enable_testing()
# Tests stamp generated photos with Exiv2 instead of committing binary fixtures.
add_library(photolab_metadata_fixtures STATIC tests/metadata_fixtures.cpp)
target_include_directories(photolab_metadata_fixtures PUBLIC tests)
target_link_libraries(photolab_metadata_fixtures PUBLIC photolab_metadata Qt6::Core PRIVATE Qt6::Gui PkgConfig::Exiv2)
add_library(photolab_test_support OBJECT tests/test_helpers.cpp src/resources.qrc)
target_link_libraries(photolab_test_support PUBLIC photolab_editor photolab_platform Qt6::Concurrent Qt6::QuickControls2 Qt6::QuickTest Qt6::Sql Qt6::Test
                      PkgConfig::LibTiff PkgConfig::LibAvif PkgConfig::LibJxl PkgConfig::LibRaw PkgConfig::Lensfun)
foreach(area imaging catalog editor backend_signal cli theme ui)
  set(name photolab_${area}_tests)
  add_executable(${name} tests/${area}_tests.cpp)
  add_dependencies(${name} photolab)
  target_link_libraries(${name} PRIVATE photolab_test_support)
  add_test(NAME ${name} COMMAND ${name})
  # Motion is off (issue #255); the tests of the motion itself clear the variable.
  # An empty config of the test's own, so the user's settings (such as the subject model chosen,
  # issue #23) never change what a test sees; tests that need a config set their own.
  set_tests_properties(${name} PROPERTIES ENVIRONMENT
                       "QT_QPA_PLATFORM=offscreen;PHOTOLAB_REDUCE_MOTION=1;XDG_CONFIG_HOME=${CMAKE_CURRENT_BINARY_DIR}/test-config/${area}")
endforeach()
target_link_libraries(photolab_cli_tests PRIVATE photolab_metadata_fixtures)
target_link_libraries(photolab_catalog_tests PRIVATE photolab_metadata_fixtures)
target_link_libraries(photolab_editor_tests PRIVATE photolab_metadata_fixtures)
target_link_libraries(photolab_ui_tests PRIVATE photolab_metadata_fixtures)
# The design tokens' checks read the QML sources and the desktop file.
target_compile_definitions(photolab_theme_tests PRIVATE PHOTOLAB_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
# The large-library benchmark (issue #244): a synthetic 10,000-photo catalog in the real UI, run by
# hand from a Release build (see the file); ctest runs a small smoke pass of it so it keeps working.
# The smoke pass reports the targets without --check: its times on a busy test machine don't fail it.
add_executable(photolab_library_benchmark tests/library_benchmark.cpp)
target_link_libraries(photolab_library_benchmark PRIVATE photolab_test_support)
add_test(NAME photolab_library_benchmark_smoke
         COMMAND photolab_library_benchmark --photos 300 --large 2 --raws 2 --frames 20)
set_tests_properties(photolab_library_benchmark_smoke PROPERTIES ENVIRONMENT
                     "QT_QPA_PLATFORM=offscreen;XDG_CONFIG_HOME=${CMAKE_CURRENT_BINARY_DIR}/test-config/benchmark")
# The metadata library needs neither the editor nor the UI.
add_executable(photolab_metadata_tests tests/metadata_tests.cpp)
target_link_libraries(photolab_metadata_tests PRIVATE photolab_metadata photolab_metadata_fixtures Qt6::Concurrent Qt6::Test)
add_test(NAME photolab_metadata_tests COMMAND photolab_metadata_tests)
set_tests_properties(photolab_metadata_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# bin/deploy-local's guard against installing an older build, and its snapshot of an
# older catalog before an upgrade (checked against this build's schema).
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME deploy_local_tests
         COMMAND Python3::Interpreter -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/deploy_local_tests.py)
set_tests_properties(deploy_local_tests PROPERTIES ENVIRONMENT "PHOTOLAB_EXECUTABLE=$<TARGET_FILE:photolab>")
# bin/pr-status's reading of review comments, from JSON fixtures.
add_test(NAME pr_status_tests
         COMMAND Python3::Interpreter -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/pr_status_tests.py)
# bin/finish-pr's checks before a merge, with a fake GitHub CLI.
add_test(NAME finish_pr_tests
         COMMAND Python3::Interpreter -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/finish_pr_tests.py)

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(TARGETS photolab RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES share/photolab.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/photolab.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/photolab)
