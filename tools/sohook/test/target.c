int target_add(int a, int b) {
    return a + b;
}

int target_ret(int a) {
    return a;
}

int target_small(void) {
    return 7;
}

int g_value = 5;

int target_global(void) {
    return g_value;
}

__attribute__((noinline)) int helper(int a) {
    return a * 3;
}

__attribute__((naked)) int target_bl(int a) {
    __asm__ volatile("stp x29, x30, [sp, #-16]!\n\tbl helper\n\tldp x29, x30, [sp], #16\n\tret");
}

__attribute__((naked)) int target_b(int a) {
    __asm__ volatile("b helper");
}
