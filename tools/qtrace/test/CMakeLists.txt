cmake_minimum_required(VERSION 3.22)
project(qtrace_test LANGUAGES C)

add_library(qtarget SHARED qtarget.c qvm.c)

add_executable(qprobe qprobe.c)
target_link_libraries(qprobe dl log)

add_executable(vmpprobe vmpprobe.c)
target_link_libraries(vmpprobe dl log)

# The probe loads libqtrace.so at runtime (dlopen), so it needs no link
# dependency on QBDI.
