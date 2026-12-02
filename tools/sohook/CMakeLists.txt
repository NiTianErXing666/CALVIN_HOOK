cmake_minimum_required(VERSION 3.22)
project(sohook LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

add_executable(sohook
    src/main.cpp
    src/elf.cpp
    src/relocator_static.cpp
    src/payload.cpp
    src/handler_build.cpp
)

target_include_directories(sohook PRIVATE
    src
    ${CMAKE_CURRENT_SOURCE_DIR}/../../app/src/main/cpp/hook_sdk/src
)
target_compile_options(sohook PRIVATE -Wall -Wextra -Wshadow)
target_compile_definitions(sohook PRIVATE
    SOHOOK_RUNTIME_DIR="${CMAKE_CURRENT_SOURCE_DIR}/runtime"
)
