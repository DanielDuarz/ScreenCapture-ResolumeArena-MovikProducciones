cmake_minimum_required(VERSION 3.21)

project(MovikScreenCapture
    VERSION 1.0.0
    DESCRIPTION "Zero-copy native macOS FFGL 2.2 Screen & Window Capture plugin for Resolume Arena"
    LANGUAGES CXX OBJCXX
)

if (NOT APPLE)
    message(FATAL_ERROR "MovikScreenCapture targets macOS (ScreenCaptureKit + IOSurface + OpenGL 4.1 Core).")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Minimum macOS 13.0 Ventura for full ScreenCaptureKit window & display support.
if (NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "Minimum macOS deployment target" FORCE)
endif()

# Build Universal binary (Apple Silicon arm64 + Intel x86_64) by default so it works
# natively on M1/M2/M3/M4 Macs and under Rosetta 2 alike.
if (NOT CMAKE_OSX_ARCHITECTURES)
    set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "macOS target architectures" FORCE)
endif()

include(FetchContent)

# Pin official Resolume FFGL 2.2 SDK (BSD-3-Clause)
FetchContent_Declare(
    ffgl_sdk
    GIT_REPOSITORY https://github.com/resolume/ffgl.git
    GIT_TAG        5b6e07840277df9ec35a228b9eb067636316350f
    GIT_SHALLOW    TRUE
)
FetchContent_GetProperties(ffgl_sdk)
if (NOT ffgl_sdk_POPULATED)
    FetchContent_Populate(ffgl_sdk)
endif()

add_library(MovikScreenCapture MODULE
    ${ffgl_sdk_SOURCE_DIR}/source/lib/FFGLSDK.cpp
    src/GLStateGuard.h
    src/ScreenCaptureEngine.h
    src/ScreenCaptureEngine.mm
    src/MovikScreenCapture.h
    src/MovikScreenCapture.cpp
)

target_include_directories(MovikScreenCapture SYSTEM PRIVATE
    ${ffgl_sdk_SOURCE_DIR}/source/lib
)
target_include_directories(MovikScreenCapture PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(MovikScreenCapture PRIVATE
    TARGET_OS_MAC=1
    GL_SILENCE_DEPRECATION=1
)

# Enable Objective-C ARC and strict warnings on our plugin sources
set_source_files_properties(
    src/ScreenCaptureEngine.mm
    PROPERTIES COMPILE_OPTIONS "-fobjc-arc;-Wall;-Wextra;-Wno-deprecated-declarations"
)
set_source_files_properties(
    src/MovikScreenCapture.cpp
    PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wno-deprecated-declarations"
)
set_source_files_properties(
    ${ffgl_sdk_SOURCE_DIR}/source/lib/FFGLSDK.cpp
    PROPERTIES COMPILE_OPTIONS "-Wno-deprecated-declarations"
)

target_link_libraries(MovikScreenCapture PRIVATE
    "-framework ScreenCaptureKit"
    "-framework OpenGL"
    "-framework CoreVideo"
    "-framework CoreMedia"
    "-framework CoreGraphics"
    "-framework IOSurface"
    "-framework Foundation"
)

# Export ONLY the FFGL C entry points to prevent any symbol collisions with Resolume or other plugins.
target_link_options(MovikScreenCapture PRIVATE
    "-Wl,-exported_symbol,_plugMain"
    "-Wl,-exported_symbol,_SetLogCallback"
)

set_target_properties(MovikScreenCapture PROPERTIES
    BUNDLE TRUE
    BUNDLE_EXTENSION "bundle"
    PREFIX ""
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/resources/Info.plist.in"
    MACOSX_BUNDLE_BUNDLE_NAME "MovikScreenCapture"
    MACOSX_BUNDLE_EXECUTABLE_NAME "MovikScreenCapture"
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.movikproducciones.ffgl.screencapture"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    XCODE_ATTRIBUTE_WRAPPER_EXTENSION "bundle"
)

# Optional smoke test executable (loads the compiled .bundle via dlopen and exercises plugMain + OpenGL 4.1 Core)
option(MOVIK_BUILD_TESTS "Build native macOS FFGL smoke test" ON)
if (MOVIK_BUILD_TESTS)
    add_executable(movik_plugin_smoke_test
        tests/plugin_smoke_test.cpp
    )
    target_include_directories(movik_plugin_smoke_test PRIVATE
        ${ffgl_sdk_SOURCE_DIR}/source/lib/ffgl
    )
    target_compile_definitions(movik_plugin_smoke_test PRIVATE
        TARGET_OS_MAC=1
        GL_SILENCE_DEPRECATION=1
    )
    target_link_libraries(movik_plugin_smoke_test PRIVATE
        "-framework OpenGL"
        "-framework CoreFoundation"
    )
    add_dependencies(movik_plugin_smoke_test MovikScreenCapture)
endif()
