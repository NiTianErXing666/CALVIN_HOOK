cmake_minimum_required(VERSION 3.22)
project(dgtrace LANGUAGES C CXX ASM)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

# Reuse the inline-hook side of CALVIN_HOOK and qtrace's QBDI engine.
# Deliberately NOT linking lsplant / java_hook: LSPlant installs a dozen
# inline hooks in libart, and the DroidGuard pipeline has shown that extra
# hooks on the traced path make QBDI diverge. The ART boundary is intercepted
# by swapping the native method's ArtMethod data pointer (data-only, DG module
# bytes untouched).
set(HOOK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../app/src/main/cpp")
set(HOOK_SDK "${HOOK_ROOT}/hook_sdk")
set(QT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../qtrace")
set(QBDI_ROOT "$ENV{QBDI_ROOT}")
if(NOT QBDI_ROOT)
    set(QBDI_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../QBDI")
endif()
set(QBDI_BUILD "${QBDI_ROOT}/build-android")

add_library(dgtrace SHARED
    device/agent.cpp
    device/dgtrace.cpp
    device/util.cpp
    # qtrace engine (static): QBDI callbacks, QTRB writer, direct-call entry.
    ${QT_ROOT}/device/dispatcher.cpp
    ${QT_ROOT}/device/callbacks.cpp
    ${QT_ROOT}/device/vm.cpp
    ${QT_ROOT}/device/thunk.cpp
    ${QT_ROOT}/device/config.cpp
    ${QT_ROOT}/device/values.cpp
    ${QT_ROOT}/device/symbols.cpp
    ${QT_ROOT}/device/jni_decode.cpp
    ${QT_ROOT}/device/writer.cpp
    ${QT_ROOT}/device/direct.cpp
    ${QT_ROOT}/device/entry.S
    # Hook engine, reused verbatim.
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

target_include_directories(dgtrace PRIVATE
    device
    ${QT_ROOT}/device
    ${HOOK_SDK}/include
    ${HOOK_SDK}/src
    ${QBDI_ROOT}/include
    ${QBDI_BUILD}/include
    ${QBDI_BUILD}/include-static
)

target_compile_options(dgtrace PRIVATE
    -Wall -Wextra -Wno-unused-parameter
    -fno-exceptions -fno-rtti
    -fvisibility=hidden -fvisibility-inlines-hidden
)
target_link_options(dgtrace PRIVATE -Wl,--exclude-libs,ALL)
target_link_libraries(dgtrace PRIVATE ${QBDI_BUILD}/libQBDI.a log android dl)
