cmake_minimum_required(VERSION 3.22)
project(sohook_test LANGUAGES C)

add_library(target SHARED target.c)

# Same code, but with each segment on its own pages: the executable LOAD then
# ends in a page of zero padding, which is where a tier-2 relay goes.
add_library(target_pad SHARED target.c)
target_link_options(target_pad PRIVATE "-Wl,-z,separate-code")

add_executable(sohook-probe probe.c)
target_link_libraries(sohook-probe dl log)
