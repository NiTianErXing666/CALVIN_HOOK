// Test target library for the qtrace probe.
#include <stdint.h>
#include <string.h>

int t_add(int a, int b) { return a + b; }

__attribute__((noinline)) int t_helper(int a) { return a * 3; }

int t_bl(int a) { return t_helper(a) + 1; }

int t_mem(int *p) {
    int v = *p;
    *p = v + 7;
    return v;
}

double t_fp(double a, double b) { return a * b; }

const char *t_str(void) { return "hello from t_str"; }

int t_strlen(const char *s) { return (int)strlen(s); }

volatile int g_sink;

__attribute__((noinline)) int t_rec(int n) {
    if (n <= 1) return 1;
    int r = t_rec(n - 1);
    g_sink = r;
    return n + r;
}

// Throughput probe: one traced invocation runs a long loop that mixes ALU
// work with a volatile load/store, so instruction-record cost and
// memory-callback cost can both be measured from a single call.
volatile uint64_t g_spin_sink;

__attribute__((noinline)) uint64_t t_spin(uint64_t n) {
    uint64_t a = 1, b = 2;
    volatile uint64_t *sink = &g_spin_sink;
    for (uint64_t i = 0; i < n; i++) {
        a = a * 3 + 1;
        b ^= a;
        *sink += b;
    }
    return a + b;
}

// A frame larger than the entry trampoline's context: it proves the tracer does
// not keep live state on the traced function's own stack.
__attribute__((noinline)) int t_bigframe(int n) {
    volatile unsigned char pad[1024];
    for (int i = 0; i < 1024; i++) pad[i] = (unsigned char)(i + n);
    return pad[100] + n;
}

// A BL whose argument is a C string literal: the call record must print the
// string pointed to by x0.
__attribute__((noinline)) int t_strarg(const char *s) { return (unsigned char)s[0]; }

volatile int g_strsink;

int t_callstr(void) {
    int r = t_strarg("hello-bl");
    g_strsink = r;  // keeps the call from becoming a tail branch
    return r;
}

__attribute__((noinline)) int t_strarg2(const char *s) { return (unsigned char)s[2]; }

// The same, but the string lives on the caller's stack: proves the argument
// printing is a real memory inspection, not literal matching.
int t_callstr2(void) {
    char buf[16];
    const char *src = "dyn-str";
    for (int i = 0; i < 8; i++) buf[i] = src[i];
    buf[7] = 0;
    int r = t_strarg2(buf);
    g_strsink = r;
    return r;
}
