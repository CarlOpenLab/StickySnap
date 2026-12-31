cmake_minimum_required(VERSION 3.21)

if(APPLE)
  set(CMAKE_OSX_DEPLOYMENT_TARGET "14.0" CACHE STRING "Minimum macOS version")
endif()
project(StickySnapPortable LANGUAGES CXX)

# 版本号：默认 0.0.3，release CI 用 -DSTICKYSNAP_VERSION=<tag> 覆盖，注入 Info.plist
set(STICKYSNAP_VERSION "0.0.3" CACHE STRING "StickySnap app version")
set(MACOSX_BUNDLE_SHORT_VERSION_STRING "${STICKYSNAP_VERSION}")
set(MACOSX_BUNDLE_BUNDLE_VERSION "${STICKYSNAP_VERSION}")
if(APPLE)
  enable_language(OBJCXX)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets)
qt_standard_project_setup()
include(CTest)
option(STICKYSNAP_BUILD_BENCHMARKS "Build performance benchmarks" OFF)
if(BUILD_TESTING OR STICKYSNAP_BUILD_BENCHMARKS)
  find_package(Qt6 REQUIRED COMPONENTS Test)
endif()

add_library(sticky_core STATIC
  src/core/annotation_model.cpp
  src/core/session_store.cpp
  src/core/settings.cpp
  src/core/selection_model.cpp
)
target_include_directories(sticky_core PUBLIC src)
target_link_libraries(sticky_core PUBLIC Qt6::Core Qt6::Gui)

set(STICKYSNAP_UI_SOURCES
  src/ui/app_controller.cpp
  src/ui/overlay_session.cpp
  src/ui/overlay_window.cpp
  src/ui/pin_manager.cpp
  src/ui/pin_window.cpp
  src/ui/settings_dialog.cpp
  src/ui/toolbar_widget.cpp
  src/ui/tray_icon.cpp
)
if(APPLE)
  set(STICKYSNAP_PLATFORM_SOURCES
    src/platform/macos/hotkeys_macos.mm
    src/platform/macos/platform_macos.mm
    src/platform/macos/screen_capture_macos.mm
  )
  set_source_files_properties(${STICKYSNAP_PLATFORM_SOURCES}
    PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
elseif(WIN32)
  set(STICKYSNAP_PLATFORM_SOURCES
    src/platform/windows/hotkeys_windows.cpp
    src/platform/windows/platform_windows.cpp
    src/platform/windows/screen_capture_windows.cpp
    src/platform/windows/ocr_windows.cpp
  )
  set(STICKYSNAP_CPPWINRT_DIR "")
  set(_cppwinrt_candidates "")
  foreach(_root
      "C:/Program Files (x86)/Windows Kits/10/Include"
      "C:/Program Files/Windows Kits/10/Include")
    file(GLOB _dirs "${_root}/*/cppwinrt")
    foreach(_dir ${_dirs})
      if(EXISTS "${_dir}/winrt/Windows.Media.Ocr.h")
        list(APPEND _cppwinrt_candidates "${_dir}")
      endif()
    endforeach()
  endforeach()
  if(_cppwinrt_candidates)
    list(SORT _cppwinrt_candidates ORDER DESCENDING)
    list(GET _cppwinrt_candidates 0 STICKYSNAP_CPPWINRT_DIR)
    message(STATUS "StickySnap: OCR enabled via ${STICKYSNAP_CPPWINRT_DIR}")
  else()
    message(STATUS "StickySnap: OCR disabled (C++/WinRT projections not found)")
  endif()
elseif(UNIX)
  find_package(X11 REQUIRED)
  set(STICKYSNAP_PLATFORM_SOURCES
    src/platform/linux/platform_linux.cpp
    src/platform/linux/hotkeys_linux.cpp
    src/platform/linux/screen_capture_linux.cpp
  )
else()
  message(FATAL_ERROR "Supported platforms are macOS, Windows and X11 Linux.")
endif()

add_library(sticky_ui STATIC ${STICKYSNAP_UI_SOURCES} ${STICKYSNAP_PLATFORM_SOURCES})
target_link_libraries(sticky_ui PUBLIC sticky_core Qt6::Widgets)
if(WIN32)
  target_compile_definitions(sticky_ui PUBLIC
    NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
  target_link_libraries(sticky_ui PUBLIC
    user32 gdi32 shell32 dwmapi advapi32 uiautomationcore)
  if(STICKYSNAP_CPPWINRT_DIR)
    target_compile_definitions(sticky_ui PRIVATE STICKYSNAP_HAVE_OCR)
    target_include_directories(sticky_ui PRIVATE "${STICKYSNAP_CPPWINRT_DIR}")
    target_link_libraries(sticky_ui PUBLIC windowsapp.lib)
  endif()
elseif(APPLE)
  target_link_libraries(sticky_ui PUBLIC
    "-framework AppKit" "-framework Carbon" "-framework Cocoa"
    "-framework CoreGraphics" "-framework CoreServices" "-framework Foundation"
    "-framework ScreenCaptureKit" "-framework ServiceManagement"
    "-framework Vision" "-framework ApplicationServices")
else()
  target_link_libraries(sticky_ui PUBLIC X11::X11 ${X11_Xext_LIB})
endif()

function(sticky_compile_options target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W3 /utf-8)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra)
  endif()
endfunction()
sticky_compile_options(sticky_core)
sticky_compile_options(sticky_ui)

function(sticky_icons target)
  qt_add_resources(${target} app_icons
    PREFIX "/icons"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/resources"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/resources/app-icon.png")
endfunction()

qt_add_executable(StickySnap src/main.cpp)
target_link_libraries(StickySnap PRIVATE sticky_ui)
sticky_compile_options(StickySnap)
sticky_icons(StickySnap)
if(WIN32)
  set_target_properties(StickySnap PROPERTIES WIN32_EXECUTABLE TRUE)
  enable_language(RC)
  string(REGEX REPLACE "\\." "," STICKYSNAP_RC_VERSION "${STICKYSNAP_VERSION}")
  set(STICKYSNAP_ICO_PATH "${CMAKE_CURRENT_SOURCE_DIR}/resources/app-icon.ico")
  configure_file(resources/app-icon.rc.in "${CMAKE_CURRENT_BINARY_DIR}/app-icon.rc" @ONLY)
  target_sources(StickySnap PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/app-icon.rc")
elseif(APPLE)
  set_target_properties(StickySnap PROPERTIES
    MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_BUNDLE_NAME "StickySnap"
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.carlopenlab.stickysnap"
    MACOSX_BUNDLE_ICON_FILE "AppIcon.icns"
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/macos/Info.plist.in")
  target_sources(StickySnap PRIVATE macos/AppIcon.icns)
  set_source_files_properties(macos/AppIcon.icns PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
endif()

if(BUILD_TESTING)
  function(sticky_add_test name source library)
    add_executable(${name} ${source})
    target_link_libraries(${name} PRIVATE ${library} Qt6::Test)
    sticky_compile_options(${name})
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
  endfunction()
  sticky_add_test(session_store_test tests/session_store_test.cpp sticky_core)
  sticky_add_test(settings_test tests/settings_test.cpp sticky_core)
  sticky_add_test(selection_model_test tests/selection_model_test.cpp sticky_core)
  sticky_add_test(annotation_model_test tests/annotation_model_test.cpp sticky_core)
  sticky_add_test(settings_dialog_test tests/settings_dialog_test.cpp sticky_ui)
  sticky_add_test(ui_render_test tests/ui_render_test.cpp sticky_ui)
  sticky_icons(ui_render_test)
  sticky_add_test(pin_manager_test tests/pin_manager_test.cpp sticky_ui)
  sticky_icons(pin_manager_test)
endif()
if(STICKYSNAP_BUILD_BENCHMARKS)
  add_executable(perf_bench tests/perf_bench.cpp)
  target_link_libraries(perf_bench PRIVATE sticky_ui Qt6::Test)
  sticky_compile_options(perf_bench)
  sticky_icons(perf_bench)
endif()
