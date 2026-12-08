// Sandboxed library that exits successfully while it initializes.

#include <stdlib.h>

__attribute__((constructor)) static void init(void) {
    exit(0);
}

int add(int a, int b) {
    return a + b;
}
