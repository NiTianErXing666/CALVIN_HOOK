cmake_minimum_required(VERSION 3.30.3)
project("hook" LANGUAGES C CXX)

# --- hook_sdk (ARM64 inline hook engine) and lsplant, both static ---
# The definitions live in a fragment so that other projects can build payloads against them.
include(hook_sdk.cmake)

# --- the one and only shared library: libhook.so ---
# hook_sdk.map lists every exported symbol; everything else stays local.
add_library(${CMAKE_PROJECT_NAME} SHARED
    native-lib.cpp
    agent_entry.cpp
    # dex-free Java hook self-test, compiled in like the inline hook one
    selftest_java_hook.cpp
    selftest_java_hook_values.cpp
    selftest_java_hook_control.cpp
    selftest_java_hook_detection.cpp
    selftest_java_hook_receiver.cpp
    selftest_java_hook_native.cpp
)
set_target_properties(${CMAKE_PROJECT_NAME} PROPERTIES
    CXX_SCAN_FOR_MODULES ON
    LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/hook_sdk.map
)
target_link_options(${CMAKE_PROJECT_NAME} PRIVATE
    "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/hook_sdk.map"
)
target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE hook_sdk lsplant log android dl)
