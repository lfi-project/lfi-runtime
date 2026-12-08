// Sandboxed library that faults while it initializes.

__attribute__((constructor)) static void init(void) {
    volatile int* p = (volatile int*) 0;
    *p = 1;
}

int add(int a, int b) {
    return a + b;
}
