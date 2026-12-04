// A small, realistic "environment check": looks at /proc/self/maps for
// instrumentation traces and at /proc/self/status for a tracer. The tracer is
// meant to observe exactly this function.
#include <jni.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int ReadPrefix(const char *path, char *buf, size_t cap) {
    FILE *f = fopen(path, "r");
    if (f == NULL) return -1;
    size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = 0;
    return (int)n;
}

JNIEXPORT jstring JNICALL Java_com_qtrace_demo_Detect_nativeCheckEnv(JNIEnv *env, jclass cls) {
    char maps[8192];
    char status[1024];
    if (ReadPrefix("/proc/self/maps", maps, sizeof(maps)) < 0) maps[0] = 0;
    if (ReadPrefix("/proc/self/status", status, sizeof(status)) < 0) status[0] = 0;

    int magisk = strstr(maps, "magisk") != NULL;
    int frida = strstr(maps, "frida") != NULL;
    int tracer_pid = 0;
    const char *line = strstr(status, "TracerPid:");
    if (line != NULL) tracer_pid = atoi(line + strlen("TracerPid:"));

    char out[256];
    snprintf(out, sizeof(out), "magisk=%d frida=%d tracer=%d", magisk, frida, tracer_pid);
    return (*env)->NewStringUTF(env, out);
}
