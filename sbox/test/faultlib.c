// Sandboxed library for the fault recovery tests: functions that fault in
// different ways.

#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <unistd.h>

int add(int a, int b) {
    return a + b;
}

int read_int(const int* p) {
    return *p;
}

int crash_null(int x) {
    volatile int* p = (volatile int*) 0;
    return *p + x;
}

void crash_trap(void) {
    __builtin_trap();
}

void crash_abort(void) {
    abort();
}

void crash_exit(int code) {
    exit(code);
}

int crash_stack_overflow(int n) {
    volatile char buf[512];
    buf[0] = (char) n;
    return crash_stack_overflow(n + 1) + buf[0];
}

// Makes the LFI pause system call, which only a context that is starting up
// may make.
long misuse_pause(void) {
    return syscall(1024);
}

typedef int (*callback_t)(int);

int call_callback(callback_t cb, int x) {
    return cb(x) + 1;
}

// Sets flags[0], then spins until flags[1] is set, without making system
// calls.
int spin(volatile int* flags) {
    flags[0] = 1;
    while (!flags[1]) {
    }
    return 42;
}

// Same as spin, but makes a system call on each iteration.
int spin_syscall(volatile int* flags) {
    flags[0] = 1;
    while (!flags[1])
        sched_yield();
    return 42;
}

// Thread tests, which need the full configuration (clone). Each returns -1 if
// threads are not available.

static void* crash_thread(void* arg) {
    (void) arg;
    volatile int* p = (volatile int*) 0;
    return (void*) (long) *p;
}

// Starts a thread that faults, and waits for it.
int join_crashing_thread(int x) {
    pthread_t t;
    if (pthread_create(&t, 0, crash_thread, 0) != 0)
        return -1;
    pthread_join(t, 0);
    return x;
}

static pthread_mutex_t idle_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t idle_cond = PTHREAD_COND_INITIALIZER;
static volatile int idle_started;

static void* idle_thread(void* arg) {
    (void) arg;
    pthread_mutex_lock(&idle_lock);
    idle_started = 1;
    for (;;)
        pthread_cond_wait(&idle_cond, &idle_lock);
    return 0;
}

// Starts a thread that waits forever.
int start_idle_thread(int x) {
    pthread_t t;
    if (pthread_create(&t, 0, idle_thread, 0) != 0)
        return -1;
    while (!idle_started) {
    }
    return x;
}

static void* exit_thread(void* arg) {
    exit((int) (long) arg);
}

// Starts a thread that exits the library with the given status.
int start_exiting_thread(int code) {
    pthread_t t;
    if (pthread_create(&t, 0, exit_thread, (void*) (long) code) != 0)
        return -1;
    return 0;
}
