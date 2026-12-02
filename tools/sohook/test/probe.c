#include <dlfcn.h>
#include <stdio.h>

// Calls every named symbol as int(int,int) in one process, so one run
// exercises all hooks installed in the library.
int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <lib.so> [symbol ...]\n", argv[0]);
        return 2;
    }
    void *h = dlopen(argv[1], RTLD_NOW);
    if (!h) {
        fprintf(stderr, "dlopen failed: %s\n", dlerror());
        return 1;
    }
    if (argc == 2) {
        int (*fn)(int, int) = (int (*)(int, int))dlsym(h, "target_add");
        if (!fn) {
            fprintf(stderr, "dlsym(target_add) failed: %s\n", dlerror());
            return 1;
        }
        printf("target_add(20,22)=%d\n", fn(20, 22));
        return 0;
    }
    for (int i = 2; i < argc; i++) {
        int (*fn)(int, int) = (int (*)(int, int))dlsym(h, argv[i]);
        if (!fn) {
            fprintf(stderr, "dlsym(%s) failed: %s\n", argv[i], dlerror());
            return 1;
        }
        printf("%s(20,22)=%d\n", argv[i], fn(20, 22));
    }
    return 0;
}
