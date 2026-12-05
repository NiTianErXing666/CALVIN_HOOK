// Probe for the VMP-hardening comparison: load a target .so and libqtrace,
// start the tracer on vmp_hash, then call vmp_selftest once.
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

typedef void (*AgentMain)(void *);

int main(int argc, char **argv) {
    const char *lib = argc > 1 ? argv[1] : "/data/local/tmp/libvmp_target.so";
    const char *tracer = argc > 2 ? argv[2] : "/data/local/tmp/libqtrace.so";
    const char *cfg = argc > 3 ? argv[3] : "/data/local/tmp/qtrace.cfg";

    void *ht = dlopen(lib, RTLD_NOW);
    if (ht == NULL) {
        fprintf(stderr, "dlopen(%s): %s\n", lib, dlerror());
        return 1;
    }
    void *hg = dlopen(tracer, RTLD_NOW);
    if (hg == NULL) {
        fprintf(stderr, "dlopen(%s): %s\n", tracer, dlerror());
        return 1;
    }
    AgentMain start = (AgentMain)dlsym(hg, "qtrace_agent_main");
    if (start == NULL) return 1;
    start((void *)cfg);
    sleep(1);

    const char *entry = argc > 4 ? argv[4] : "vmp_selftest";
    uint64_t (*selftest)(void) = (uint64_t(*)(void))dlsym(ht, entry);
    if (selftest == NULL) {
        fprintf(stderr, "dlsym(%s): %s\n", entry, dlerror());
        return 1;
    }
    printf("%s=%llu\n", entry, (unsigned long long)selftest());
    fflush(stdout);
    return 0;
}
