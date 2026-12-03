cmake_minimum_required(VERSION 3.24)
project(EverythingEQ VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(EEQ_BUILD_TESTS "Build unit tests" ON)
option(EEQ_BUILD_TOOLS "Build offline tools (render, fmfit)" ON)

include(FetchContent)

FetchContent_Declare(nlohmann_json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(nlohmann_json)

add_subdirectory(dsp)
add_subdirectory(model)

# The tests and tools keep an Engine (about 600 KB) on the stack, which
# overflows Windows' 1 MB default.  Give their executables macOS's 8 MB.
# (The plugin holds its Engine on the heap; its audio path needs ~25 KB.)
if(MSVC)
  add_link_options(/STACK:8388608)
endif()

if(EEQ_BUILD_TOOLS)
  add_subdirectory(tools)
endif()

if(EEQ_BUILD_TESTS)
  FetchContent_Declare(Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG v3.7.1
    GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(Catch2)
  enable_testing()
  add_subdirectory(tests)
endif()
