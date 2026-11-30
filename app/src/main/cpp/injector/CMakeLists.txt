cmake_minimum_required(VERSION 3.22)
project(hook_inject LANGUAGES CXX)

if(NOT ANDROID OR NOT ANDROID_ABI STREQUAL "arm64-v8a")
    message(FATAL_ERROR "hook-inject is an arm64 Android build; run build.sh")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Fully static so it runs from /data/local/tmp on any device.
add_executable(hook-inject main.cpp remote.cpp)
target_compile_options(hook-inject PRIVATE -Wall -Wextra -Os)
target_link_options(hook-inject PRIVATE -static -Wl,--strip-all)

# Test payload: logs when loaded and exports probe_main.
add_library(probe SHARED probe.cpp)
target_link_libraries(probe PRIVATE log)
target_compile_options(probe PRIVATE -Wall -Wextra -Os -fvisibility=hidden)
target_link_options(probe PRIVATE -Wl,--strip-all)
