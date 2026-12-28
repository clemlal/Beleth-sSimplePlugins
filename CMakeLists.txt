cmake_minimum_required(VERSION 3.24)

if(APPLE)
  set(CMAKE_OSX_DEPLOYMENT_TARGET 11.0 CACHE STRING "Oldest supported macOS")
endif()
if(WIN32)
  # Plugins must run on machines without the Visual C++ redistributable.
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

project(BelethSimplePlugins VERSION 0.1.0 DESCRIPTION "Simple, free, low-latency audio plugins"
        HOMEPAGE_URL "https://github.com/clemlal/Beleth-sSimplePlugins" LANGUAGES C CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)

option(BELETH_BUILD_PLUGINS "Build the CLAP, VST3 and Audio Unit plugins" ON)
option(BELETH_BUILD_TESTS "Build the tests and the screenshot tool" ON)
option(BELETH_WARNINGS_AS_ERRORS "Fail on compiler warnings in our own code" OFF)
option(BELETH_SANITIZE "Build with address and undefined behaviour sanitizers" OFF)

set(BELETH_CODESIGN_IDENTITY "-" CACHE STRING "macOS signing identity; - signs ad hoc, for local use")

if(BELETH_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

include(cmake/Dependencies.cmake)
include(cmake/BelethPlugin.cmake)

add_library(beleth-warnings INTERFACE)
if(MSVC)
  target_compile_options(beleth-warnings INTERFACE /W4 /utf-8 $<$<BOOL:${BELETH_WARNINGS_AS_ERRORS}>:/WX>)
  # Otherwise standard functions such as getenv and sscanf are reported as unsafe.
  target_compile_definitions(beleth-warnings INTERFACE _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(beleth-warnings INTERFACE -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion
                                                   $<$<BOOL:${BELETH_WARNINGS_AS_ERRORS}>:-Werror>)
endif()

# Everything the plugins share.
add_library(beleth-core STATIC
  src/bsp/core/clap_adapter.cpp
  src/bsp/core/params.cpp
  src/bsp/core/presets.cpp
  src/bsp/dsp/audio_file.cpp
  src/bsp/gui/canvas.cpp
  src/bsp/gui/editor.cpp
  src/bsp/gui/fonts.cpp
  src/bsp/gui/graphs.cpp
  src/bsp/net/audio_link.cpp
  src/bsp/net/udp_socket.cpp)
target_include_directories(beleth-core PUBLIC src)
target_include_directories(beleth-core SYSTEM PRIVATE third_party/dr_libs third_party/stb)
target_compile_definitions(beleth-core PUBLIC BSP_VERSION="${PROJECT_VERSION}" BSP_URL="${PROJECT_HOMEPAGE_URL}")
target_link_libraries(beleth-core PUBLIC clap PRIVATE beleth-warnings)
beleth_embed(beleth-core "${PROJECT_SOURCE_DIR}/third_party/inter/Inter-Regular-subset.ttf" beleth_font_regular)
beleth_embed(beleth-core "${PROJECT_SOURCE_DIR}/third_party/inter/Inter-SemiBold-subset.ttf" beleth_font_semibold)

if(APPLE)
  enable_language(OBJCXX)
  set(CMAKE_OBJCXX_STANDARD 20)
  target_sources(beleth-core PRIVATE src/bsp/gui/window_mac.mm)
  target_link_libraries(beleth-core PUBLIC "-framework Cocoa")
elseif(WIN32)
  target_sources(beleth-core PRIVATE src/bsp/gui/window_win.cpp)
  target_link_libraries(beleth-core PUBLIC user32 gdi32 comdlg32 shell32 ws2_32)
else()
  find_package(X11 REQUIRED)
  find_package(Threads REQUIRED)
  target_sources(beleth-core PRIVATE src/bsp/gui/window_x11.cpp)
  target_link_libraries(beleth-core PUBLIC X11::X11 Threads::Threads)
endif()

add_subdirectory(plugins)

if(BELETH_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
