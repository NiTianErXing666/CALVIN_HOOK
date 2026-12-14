cmake_minimum_required(VERSION 3.22)
project(qtrace LANGUAGES C CXX ASM)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

# QBDI source tree (must contain build-android/libQBDI.a and the generated
# include dirs). Override with -DQBDI_ROOT=... or the QBDI_ROOT env var.
set(QBDI_ROOT "$ENV{QBDI_ROOT}" CACHE PATH "QBDI source root")
if(NOT QBDI_ROOT)
    set(QBDI_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../QBDI")
endif()
set(QBDI_BUILD "${QBDI_ROOT}/build-android")

set(HOOK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../app/src/main/cpp")
set(HOOK_SDK "${HOOK_ROOT}/hook_sdk")

add_library(qtrace SHARED
    device/agent.cpp
    device/dispatcher.cpp
    device/callbacks.cpp
    device/vm.cpp
    device/target.cpp
    device/thunk.cpp
    device/config.cpp
    device/values.cpp
    device/symbols.cpp
    device/jni_decode.cpp
    device/writer.cpp
    device/direct.cpp
    device/entry.S
    # Hook engine (inline hook + ELF symbol resolver), reused verbatim.
    ${HOOK_SDK}/src/hook_api.cpp
    ${HOOK_SDK}/src/relocator.cpp
    ${HOOK_SDK}/src/code_patch.cpp
    ${HOOK_SDK}/src/memory_allocator.cpp
    ${HOOK_SDK}/src/memory_map.cpp
    ${HOOK_SDK}/src/elf_symbol_resolver.cpp
    ${HOOK_SDK}/src/xz/xz_crc32.c
    ${HOOK_SDK}/src/xz/xz_dec.c
    ${HOOK_SDK}/src/xz/xz_dec_bcj.c
    ${HOOK_SDK}/src/xz/xz_dec_lzma2.c
    ${HOOK_SDK}/src/xz/xz_dec_stream.c
)

target_include_directories(qtrace PRIVATE
    device
    ${HOOK_SDK}/include
    ${HOOK_SDK}/src
    ${QBDI_ROOT}/include
    ${QBDI_BUILD}/include
    ${QBDI_BUILD}/include-static
)

target_compile_options(qtrace PRIVATE
    -Wall -Wextra -Wno-unused-parameter
    -fno-exceptions -fno-rtti
    -fvisibility=hidden -fvisibility-inlines-hidden
)

target_link_libraries(qtrace PRIVATE
    ${QBDI_BUILD}/libQBDI.a
    log dl
)

set_target_properties(qtrace PROPERTIES OUTPUT_NAME qtrace)
