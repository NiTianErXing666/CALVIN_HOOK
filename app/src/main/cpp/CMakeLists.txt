cmake_minimum_required(VERSION 3.30.3)
project("hook" LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# --- hook_sdk: ARM64 inline hook engine ---
add_library(hook_sdk STATIC
    hook_sdk/src/code_patch.cpp
    hook_sdk/src/elf_symbol_resolver.cpp
    hook_sdk/src/hook_api.cpp
    # Java hooks from C++ without any dex
    hook_sdk/src/java_hook.cpp
    hook_sdk/src/java_hook_api.cpp
    hook_sdk/src/java_hook_stealth.cpp
    hook_sdk/src/jni_thunk.cpp
    hook_sdk/src/memory_allocator.cpp
    hook_sdk/src/memory_map.cpp
    hook_sdk/src/relocator.cpp
    # xz-embedded (Linux kernel lib/xz, 0BSD license), used for .gnu_debugdata
    hook_sdk/src/xz/xz_dec.c
    hook_sdk/src/xz/xz_crc32.c
    hook_sdk/src/xz/xz_dec_stream.c
    hook_sdk/src/xz/xz_dec_lzma2.c
    hook_sdk/src/xz/xz_dec_bcj.c
)
target_include_directories(hook_sdk PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/hook_sdk/include
    ${CMAKE_CURRENT_SOURCE_DIR}/hook_sdk/src
    ${CMAKE_CURRENT_SOURCE_DIR}/hook_sdk/src/xz
)
target_include_directories(hook_sdk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/lsplant/include)
target_link_libraries(hook_sdk PUBLIC log dl)
target_compile_options(hook_sdk PRIVATE -fvisibility=hidden -Wall -Wextra)

# --- lsplant: Java method hook engine, linked in statically ---
set(DEX_BUILDER_BUILD_SHARED OFF CACHE INTERNAL "" FORCE)
add_subdirectory(lsplant)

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
