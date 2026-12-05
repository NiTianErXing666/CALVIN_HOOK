// Device self-test: load the target library, start the tracer on t_add, then
// call every probe function and print the results. Run it as a normal binary
// (adb shell) or as an injected payload.
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef void (*AgentMain)(void *);

static void *MustSym(void *h, const char *name) {
    void *p = dlsym(h, name);
    if (p == NULL) fprintf(stderr, "dlsym(%s): %s\n", name, dlerror());
    return p;
}

static int (*g_add)(int, int);

static void *AddWorker(void *arg) {
    long sum = 0;
    for (int i = 0; i < 5; i++) sum += g_add(20, 22);
    return (void *)sum;
}

int main(int argc, char **argv) {
    const char *lib = argc > 1 ? argv[1] : "/data/local/tmp/libqtarget.so";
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
    AgentMain start = (AgentMain)MustSym(hg, "qtrace_agent_main");
    if (start == NULL) return 1;
    start((void *)cfg);
    sleep(1);

    int (*add)(int, int) = (int (*)(int, int))MustSym(ht, "t_add");
    int (*bl)(int) = (int (*)(int))MustSym(ht, "t_bl");
    int (*mem)(int *) = (int (*)(int *))MustSym(ht, "t_mem");
    double (*fp)(double, double) = (double (*)(double, double))MustSym(ht, "t_fp");
    const char *(*str)(void) = (const char *(*)(void))MustSym(ht, "t_str");
    int (*strlen_fn)(const char *) = (int (*)(const char *))MustSym(ht, "t_strlen");
    int (*rec)(int) = (int (*)(int))MustSym(ht, "t_rec");
    int (*bigframe)(int) = (int (*)(int))MustSym(ht, "t_bigframe");
    int (*callstr)(void) = (int (*)(void))MustSym(ht, "t_callstr");
    int (*callstr2)(void) = (int (*)(void))MustSym(ht, "t_callstr2");
    if (!add || !bl || !mem || !fp || !str || !strlen_fn || !rec || !bigframe || !callstr ||
        !callstr2) {
        return 1;
    }

    int v = 5;
    printf("t_add(20,22)=%d\n", add(20, 22));
    printf("t_bl(20)=%d\n", bl(20));
    printf("t_mem(5)=%d v=%d\n", mem(&v), v);
    printf("t_fp(1.5,2)=%f\n", fp(1.5, 2.0));
    printf("t_str()=%s\n", str());
    printf("t_strlen(abcd)=%d\n", strlen_fn("abcd"));
    printf("t_rec(4)=%d\n", rec(4));
    printf("t_bigframe(1)=%d\n", bigframe(1));
    printf("t_callstr()=%d\n", callstr());
    printf("t_callstr2()=%d\n", callstr2());

    // Threaded mode: both threads call the hooked function; each must get its
    // own trace file and the correct results.
    if (argc > 4 && strcmp(argv[4], "mt") == 0) {
        g_add = add;
        pthread_t t1, t2;
        void *r1 = NULL, *r2 = NULL;
        pthread_create(&t1, NULL, AddWorker, NULL);
        pthread_create(&t2, NULL, AddWorker, NULL);
        pthread_join(t1, &r1);
        pthread_join(t2, &r2);
        printf("mt sums %ld %ld\n", (long)r1, (long)r2);
    }
    if (argc > 4 && strcmp(argv[4], "loop") == 0) {
        long sum = 0;
        for (int i = 0; i < 20000; i++) sum += add(1, 1);
        printf("loop sum %ld\n", sum);
    }
    // Throughput: one traced call, N loop iterations, elapsed time printed.
    if (argc > 5 && strcmp(argv[4], "spin") == 0) {
        uint64_t (*spin)(uint64_t) = (uint64_t (*)(uint64_t))dlsym(ht, "t_spin");
        if (spin == NULL) {
            fprintf(stderr, "dlsym(t_spin): %s\n", dlerror());
            return 1;
        }
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        uint64_t r = spin(strtoull(argv[5], NULL, 0));
        clock_gettime(CLOCK_MONOTONIC, &t1);
        double ms = (double)(t1.tv_sec - t0.tv_sec) * 1000.0 +
                    (double)(t1.tv_nsec - t0.tv_nsec) / 1e6;
        printf("spin r=%llu elapsed_ms=%.1f\n", (unsigned long long)r, ms);
    }
    // VMP stand-in: the traced target is vm_run, whose switch dispatches to
    // the MOV/ADD/XOR/ST/LD/HALT handlers.
    if (argc > 4 && strcmp(argv[4], "vm") == 0) {
        uint64_t (*vms)(uint64_t *, uint64_t *) =
            (uint64_t(*)(uint64_t *, uint64_t *))MustSym(ht, "vm_selftest");
        if (vms == NULL) return 1;
        uint64_t r0 = 0, r1 = 0;
        uint64_t r = vms(&r0, &r1);
        printf("vm=%llu r0=%llu r1=%llu\n", (unsigned long long)r,
               (unsigned long long)r0, (unsigned long long)r1);
    }
    fflush(stdout);
    return 0;
}
