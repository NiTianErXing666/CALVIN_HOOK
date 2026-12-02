# The engine as two static targets, hook_sdk and lsplant, for any project that wants to build a
# payload against this library without copying its sources:
#
#   include(<CALVIN_HOOK>/app/src/main/cpp/hook_sdk.cmake)
#   add_library(my_payload SHARED payload.cpp)
#   target_link_libraries(my_payload PRIVATE hook_sdk lsplant log android dl)
#
# The including project has to enable both languages, C and C++: the dex builder under
# lsplant is C. Included by this directory's CMakeLists.txt as well, so there is one definition.
# Everything is relative to this file; it does not call project().

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# --- hook_sdk: ARM64 inline hook engine ---
add_library(hook_sdk STATIC
    ${CMAKE_CURRENT_LIST_DIR}/hook_sdk/src/code_patch.cpp
    ${CMAKE_CURRENT_LIST_DIR}/hook_sdk/src/elf_symbol_resolver.cpp
    ${CMAKE_CURRENT_LIST_DIR}/hook_sdk/src/hook_api.cpp
    # Java hooks from C++ without any dex
    ${CMAKE_CURRENT_LIST_DIR}/hook_sdk/src/java_hook.cpp
    ${CMAKE_CURRENT_LIST_DIR}/hook_sdk/src/java_hook_api.cpp
    ${CMAKE_CURRENT_LIST_DIR}/hook_sdk/src/java_hook_stealth.cpp
    ${CMAKE_CURRENT_LIST_DIR}/hook_sdk/src/jni_thunk.cpp
    ${CMAKE_CURRENT_LIST_DIR}/hook_sdk/src/memory_allocator.cpp
    ${CMAKE_CURRENT_LIST_DIR}/hook_sdk/src/memory_map.cpp
    ${CMAKE_CURRENT_LIST_DIR}/hook_sdk/src/relocator.cpp
    # xz-embedded (Linux kernel lib/xz, 0BSD license), used for .gnu_debugdata
    ${CMAKE_CURRENT_LIST_DIR}/hook_sdk/src/xz/xz_dec.c
    ${CMAKE_CURRENT_LIST_DIR}/hook_sdk/src/xz/xz_crc32.c
    ${CMAKE_CURRENT_LIST_DIR}/hook_sdk/src/xz/xz_dec_stream.c
    ${CMAKE_CURRENT_LIST_DIR}/hook_sdk/src/xz/xz_dec_lzma2.c
    ${CMAKE_CURRENT_LIST_DIR}/hook_sdk/src/xz/xz_dec_bcj.c
)
target_include_directories(hook_sdk PUBLIC
    ${CMAKE_CURRENT_LIST_DIR}/hook_sdk/include
    ${CMAKE_CURRENT_LIST_DIR}/hook_sdk/src
    ${CMAKE_CURRENT_LIST_DIR}/hook_sdk/src/xz
)
target_include_directories(hook_sdk PRIVATE ${CMAKE_CURRENT_LIST_DIR}/lsplant/include)
target_link_libraries(hook_sdk PUBLIC log dl)
target_compile_options(hook_sdk PRIVATE -fvisibility=hidden -Wall -Wextra)

# --- lsplant: Java method hook engine, linked in statically ---
set(DEX_BUILDER_BUILD_SHARED OFF CACHE INTERNAL "" FORCE)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/lsplant ${CMAKE_CURRENT_BINARY_DIR}/lsplant)
