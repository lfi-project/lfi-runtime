// Tests recovering from faults in sandbox code (lfi_box_enable_recovery).

#include "lfi_arch.h"
#include "lfi_core.h"
#include "test.h"
#include "test_progs.h"

#include <assert.h>
#include <fenv.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(LFI_ARCH_ARM64)

// Calls an unsupported runtime call slot (lfi_rtcall_bad).
static uint8_t prog_badrt[] = {
    0x7e, 0x03, 0x5f, 0xf8, // ldur x30, [x27, #-16]
    0xc0, 0x03, 0x3f, 0xd6, // blr x30
};

// Makes a system call.
static uint8_t prog_sys[] = {
    0x7e, 0x83, 0x5f, 0xf8, // ldur x30, [x27, #-8]
    0xc0, 0x03, 0x3f, 0xd6, // blr x30
};

// Recurses until the stack overflows.
static uint8_t prog_recurse[] = {
    0xfd, 0x7b, 0xbf, 0xa9, // stp x29, x30, [sp, #-16]!
    0xff, 0xff, 0xff, 0x97, // bl prog_recurse
};

// Calls the callback in x0 with the argument in w1, then makes a system call.
static uint8_t prog_cbsys[] = {
    0xe2, 0x03, 0x00, 0xaa, // mov x2, x0
    0xe0, 0x03, 0x01, 0x2a, // mov w0, w1
    0x7c, 0x43, 0x22, 0x8b, // add x28, x27, w2, uxtw
    0x80, 0x03, 0x3f, 0xd6, // blr x28
    0x7e, 0x83, 0x5f, 0xf8, // ldur x30, [x27, #-8]
    0xc0, 0x03, 0x3f, 0xd6, // blr x30
};

#define TRAP_SIGNAL SIGTRAP

#elif defined(LFI_ARCH_X64)

static uint8_t prog_badrt[] = {
    // clang-format off
    0x41, 0xff, 0x66, 0xf0, // jmp *-0x10(%r14)
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc,
    // clang-format on
};

static uint8_t prog_sys[] = {
    // clang-format off
    0x4c, 0x8d, 0x1d, 0x04, 0x00, 0x00, 0x00, // lea 0x4(%rip), %r11
    0x41, 0xff, 0x66, 0xf8,                   // jmp *-0x8(%r14)
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    // clang-format on
};

static uint8_t prog_recurse[] = {
    // clang-format off
    0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, // nop
    0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, // nop
    0x0f, 0x1f, 0x40, 0x00,                                     // nop
    0x0f, 0x1f, 0x00,                                           // nop
    0xe8, 0xe0, 0xff, 0xff, 0xff, // call prog_recurse
    // clang-format on
};

static uint8_t prog_cbsys[] = {
    // clang-format off
    0x48, 0x89, 0xf8, // mov %rdi, %rax
    0x89, 0xf7,       // mov %esi, %edi
    0x83, 0xe0, 0xe0, // and $0xffffffe0, %eax
    0x4c, 0x09, 0xf0, // or %r14, %rax
    0x66, 0x2e, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, // nop
    0x0f, 0x1f, 0x40, 0x00,                                     // nop
    0x0f, 0x1f, 0x40, 0x00,                                     // nop
    0x90,                                                       // nop
    0xff, 0xd0,                                   // call *%rax
    0x4c, 0x8d, 0x1d, 0x04, 0x00, 0x00, 0x00,     // lea 0x4(%rip), %r11
    0x41, 0xff, 0x66, 0xf8,                       // jmp *-0x8(%r14)
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    // clang-format on
};

_Static_assert(sizeof(prog_cbsys) == 64, "prog_cbsys is two bundles");

#define TRAP_SIGNAL SIGILL

extern char lfi_fault_site_tramp[] __asm__("lfi_fault_site_tramp");
extern char lfi_fault_site_cb0[] __asm__("lfi_fault_site_cb0");

#endif

_Static_assert(sizeof(prog) <= 32 && sizeof(prog_cb) <= 32 &&
        sizeof(prog_badrt) <= 32 && sizeof(prog_sys) <= 32 &&
        sizeof(prog_recurse) <= 32,
    "test programs must fit in a bundle-aligned slot");

static struct LFIEngine *engine;

// One sandbox with every test program loaded, and a context to run them on.
struct Env {
    struct LFIBox *box;
    struct LFIContext *ctx;
    lfiptr p_add, p_cb, p_badrt, p_sys, p_recurse, p_cbsys;
    // An address in the sandbox's lower guard region.
    lfiptr p_unmapped;
};

static lfiptr
load(struct Env *e, lfiptr code, size_t slot, const uint8_t *prog, size_t n)
{
    return lfi_box_copyto(e->box, code + 32 * slot, prog, n);
}

static struct Env
env_new(bool recover)
{
    size_t pagesize = getpagesize();
    struct Env e = { 0 };
    e.box = lfi_box_new(engine);
    assert(e.box);
    if (recover) {
        bool ok = lfi_box_enable_recovery(e.box);
        assert(ok);
    }

    lfiptr code = lfi_box_mapany(e.box, pagesize,
        LFI_PROT_READ | LFI_PROT_WRITE, LFI_MAP_ANONYMOUS | LFI_MAP_PRIVATE, -1,
        0);
    assert(code != (lfiptr) -1);
#if defined(LFI_ARCH_X64)
    memset((void *) lfi_box_l2p(e.box, code), 0xcc, pagesize);
#endif
    e.p_add = load(&e, code, 0, prog, sizeof(prog));
    e.p_cb = load(&e, code, 1, prog_cb, sizeof(prog_cb));
    e.p_badrt = load(&e, code, 2, prog_badrt, sizeof(prog_badrt));
    e.p_sys = load(&e, code, 3, prog_sys, sizeof(prog_sys));
    e.p_recurse = load(&e, code, 4, prog_recurse, sizeof(prog_recurse));
    e.p_cbsys = load(&e, code, 5, prog_cbsys, sizeof(prog_cbsys));
    bool ret_ok = lfi_box_init_ret(e.box);
    assert(ret_ok);
    int r = lfi_box_mprotect(e.box, code, pagesize,
        LFI_PROT_READ | LFI_PROT_EXEC);
    assert(r == 0);

    e.p_unmapped = lfi_box_info(e.box).base;

    e.ctx = lfi_ctx_new(e.box, NULL);
    assert(e.ctx);
    lfiptr stack = lfi_box_mapany(e.box, 4 * pagesize,
        LFI_PROT_READ | LFI_PROT_WRITE, LFI_MAP_ANONYMOUS | LFI_MAP_PRIVATE, -1,
        0);
    assert(stack != (lfiptr) -1);
#if defined(LFI_ARCH_X64)
    lfi_ctx_regs(e.ctx)->rsp = stack + 4 * pagesize;
#elif defined(LFI_ARCH_ARM64)
    lfi_ctx_regs(e.ctx)->sp = stack + 4 * pagesize;
#endif
    return e;
}

static void
env_free(struct Env *e)
{
    lfi_ctx_free(e->ctx);
    lfi_box_free(e->box);
}

static uint64_t
sandbox_sp(struct LFIContext *ctx)
{
#if defined(LFI_ARCH_X64)
    return lfi_ctx_regs(ctx)->rsp;
#elif defined(LFI_ARCH_ARM64)
    return lfi_ctx_regs(ctx)->sp;
#endif
}

static int
add(struct Env *e, int a, int b)
{
    return LFI_INVOKE(e->box, &e->ctx, e->p_add, int, (int, int), a, b);
}

static int
call(struct Env *e, lfiptr fn)
{
    return LFI_INVOKE(e->box, &e->ctx, fn, int, (int, int), 1, 2);
}

// Checks that the box has faulted with the given signal, and returns the
// fault's pc.
static uintptr_t
check_signal_fault(struct Env *e, int signo)
{
    struct LFIFaultInfo info;
    bool faulted = lfi_box_faulted(e->box, &info);
    assert(faulted);
    assert(info.kind == LFI_FAULT_SIGNAL);
    assert(info.signo == signo);
    return info.pc;
}

// A host handler installed before recovery is enabled. It records signals
// sent with raise and lets any real fault take the default action.
static volatile sig_atomic_t host_raised;

static void
host_handler(int sig, siginfo_t *si, void *uc)
{
    (void) uc;
    if (si->si_code <= 0) {
        host_raised = sig;
        return;
    }
    signal(sig, SIG_DFL);
}

static struct Env *cur;

// Calls into the sandbox again, which faults, and then returns normally.
static int
nested_fault_cb(int a)
{
    int x = call(cur, cur->p_unmapped);
    assert(x == 0);
    assert(lfi_ctx_fault_status(cur->ctx));
    assert(lfi_box_faulted(cur->box, NULL));
    return a + 100;
}

// Calls into the sandbox again, which faults, and then asks to abort the
// callback anyway.
static int
nested_fault_abort_cb(int a)
{
    int x = call(cur, cur->p_unmapped);
    assert(x == 0);
    lfi_ctx_abort_cb(cur->ctx);
    return a + 100;
}

static void
set_args(struct LFIContext *ctx, uint64_t a0, uint64_t a1)
{
#if defined(LFI_ARCH_X64)
    lfi_ctx_regs(ctx)->rdi = a0;
    lfi_ctx_regs(ctx)->rsi = a1;
#elif defined(LFI_ARCH_ARM64)
    lfi_ctx_regs(ctx)->x0 = a0;
    lfi_ctx_regs(ctx)->x1 = a1;
#endif
}

static void *cb_inner;
static int outer_result;

// Calls into the sandbox with a callback that makes an invocation that
// faults, and records what that call returned.
static int
outer_cb(int a)
{
    outer_result = LFI_INVOKE(cur->box, &cur->ctx, cur->p_cb, int,
        (int (*)(int), int), cb_inner, a);
    assert(lfi_ctx_fault_status(cur->ctx));
    return a + 100;
}

// Leaves the sandbox stack pointer at an unmapped address, which the
// callback's return on x86-64 reads.
static int
bad_sp_cb(int a)
{
#if defined(LFI_ARCH_X64)
    lfi_ctx_regs(cur->ctx)->rsp = cur->p_unmapped + 64;
#elif defined(LFI_ARCH_ARM64)
    lfi_ctx_regs(cur->ctx)->sp = cur->p_unmapped + 64;
#endif
    return a + 1;
}

// Sets a non-default rounding mode for the sandbox.
static void
set_sandbox_rounding(struct LFIContext *ctx)
{
#if defined(LFI_ARCH_X64)
    lfi_ctx_regs(ctx)->fcw = 0x0f7f;
    lfi_ctx_regs(ctx)->mxcsr = 0x7f80;
#elif defined(LFI_ARCH_ARM64)
    lfi_ctx_regs(ctx)->fpcr = 3 << 22;
#endif
}

#define NTHREADS 4

struct RaceArg {
    struct Env *e;
    struct LFIContext *ctx;
    pthread_barrier_t *barrier;
    int result;
    bool fault_status;
};

static void *
race_thread(void *p)
{
    struct RaceArg *a = p;
    size_t size = 64 * 1024;
    stack_t ss = { .ss_sp = malloc(size), .ss_size = size };
    assert(ss.ss_sp && sigaltstack(&ss, NULL) == 0);
    pthread_barrier_wait(a->barrier);
    a->result = LFI_INVOKE(a->e->box, &a->ctx, a->e->p_unmapped, int,
        (int, int), 1, 2);
    a->fault_status = lfi_ctx_fault_status(a->ctx);
    assert(lfi_box_faulted(a->e->box, NULL));
    ss.ss_flags = SS_DISABLE;
    sigaltstack(&ss, NULL);
    free(ss.ss_sp);
    return NULL;
}

static struct LFIContext *
ctx_with_stack(struct LFIBox *box)
{
    size_t size = 4 * getpagesize();
    struct LFIContext *ctx = lfi_ctx_new(box, NULL);
    assert(ctx);
    lfiptr stack = lfi_box_mapany(box, size, LFI_PROT_READ | LFI_PROT_WRITE,
        LFI_MAP_ANONYMOUS | LFI_MAP_PRIVATE, -1, 0);
    assert(stack != (lfiptr) -1);
#if defined(LFI_ARCH_X64)
    lfi_ctx_regs(ctx)->rsp = stack + size;
#elif defined(LFI_ARCH_ARM64)
    lfi_ctx_regs(ctx)->sp = stack + size;
#endif
    return ctx;
}

static struct LFIContext *other_ctx;

// Faults the box through another context, and then calls in on this one.
static int
other_fault_cb(int a)
{
    int x = LFI_INVOKE(cur->box, &other_ctx, cur->p_unmapped, int, (int, int),
        1, 2);
    assert(x == 0 && lfi_box_faulted(cur->box, NULL));
    assert(add(cur, 1, 2) == 0);
    return a + 1;
}

// Struct callbacks take their argument from and leave their return value in
// the context's registers.
static void
struct_ret(struct LFIContext *ctx, uint64_t v)
{
#if defined(LFI_ARCH_X64)
    lfi_ctx_regs(ctx)->rax = v;
#elif defined(LFI_ARCH_ARM64)
    lfi_ctx_regs(ctx)->x0 = v;
#endif
}

static uint64_t
struct_result(struct LFIContext *ctx)
{
#if defined(LFI_ARCH_X64)
    return lfi_ctx_regs(ctx)->rax;
#elif defined(LFI_ARCH_ARM64)
    return lfi_ctx_regs(ctx)->x0;
#endif
}

// A struct callback that calls into the sandbox again, which faults.
static void
struct_fault_cb(void)
{
    assert(call(cur, cur->p_unmapped) == 0);
    struct_ret(cur->ctx, 123);
}

static int sys_calls;

// Treats every system call as the sandbox asking to exit.
static void
sys_exit_handler(struct LFIContext *ctx)
{
    sys_calls++;
    struct LFIFaultInfo info = { .kind = LFI_FAULT_EXIT, .code = 7 };
    lfi_ctx_fault(ctx, &info);
    // Only reached when recovery is not enabled.
    lfi_ctx_exit(ctx, 99);
}

// Runs fn in a child process and returns the signal that terminated it, or 0
// if it exited.
static int
child_status(void (*fn)(void), int *exit_code)
{
    fflush(stdout);
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        fn();
        _exit(0);
    }
    int status;
    pid_t w = waitpid(pid, &status, 0);
    assert(w == pid);
    if (exit_code)
        *exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return WIFSIGNALED(status) ? WTERMSIG(status) : 0;
}

static int
child_signal(void (*fn)(void))
{
    return child_status(fn, NULL);
}

static void
fault_without_recovery(void)
{
    struct Env e = env_new(false);
    call(&e, e.p_unmapped);
}

// A host handler that hands faults to the runtime first, for hosts that do
// not use lfi_install_fault_handlers.
static void
own_handler(int sig, siginfo_t *si, void *uc)
{
    if (lfi_handle_signal(sig, si, uc))
        return;
    signal(sig, SIG_DFL);
}

static void
recover_with_own_handler(void)
{
    struct sigaction sa = { 0 };
    sa.sa_sigaction = own_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigfillset(&sa.sa_mask);
    int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP };
    for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++)
        sigaction(sigs[i], &sa, NULL);

    struct Env e = env_new(true);
    if (call(&e, e.p_unmapped) != 0 || !lfi_ctx_fault_status(e.ctx))
        _exit(1);
    if (call(&e, e.p_badrt) != 0 || add(&e, 1, 2) != 0)
        _exit(1);
    struct Env f = env_new(true);
    if (call(&f, f.p_recurse) != 0 || !lfi_box_faulted(f.box, NULL))
        _exit(1);
    _exit(42);
}

static void
resethand_handler(int sig, siginfo_t *si, void *uc)
{
    (void) sig, (void) si, (void) uc;
}

// A previous handler installed with SA_RESETHAND returns, and expects the
// fault to take the default action when it happens again.
static void
chain_resethand(void)
{
    struct sigaction sa = { 0 };
    sa.sa_sigaction = resethand_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    bool ok = lfi_install_fault_handlers();
    assert(ok);
    volatile uintptr_t addr = 8;
    *(volatile int *) addr = 1;
}

// Previous dispositions that are SIG_DFL or SIG_IGN with SA_SIGINFO set.
static void
chain_default_siginfo(void)
{
    struct sigaction sa = { 0 };
    sa.sa_handler = SIG_IGN;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGBUS, &sa, NULL);
    sa.sa_handler = SIG_DFL;
    sigaction(SIGTRAP, &sa, NULL);
    bool ok = lfi_install_fault_handlers();
    assert(ok);
    raise(SIGBUS);
#if defined(LFI_ARCH_X64)
    __asm__ volatile("int3");
#elif defined(LFI_ARCH_ARM64)
    __asm__ volatile("brk #0");
#endif
}

static volatile sig_atomic_t resethand_calls;

static void
counting_resethand_handler(int sig, siginfo_t *si, void *uc)
{
    (void) sig, (void) si, (void) uc;
    resethand_calls++;
}

// Passing a signal to a previous SA_RESETHAND handler leaves recovery in
// place.
static void
recover_after_resethand(void)
{
    struct sigaction sa = { 0 };
    sa.sa_sigaction = counting_resethand_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    bool ok = lfi_install_fault_handlers();
    assert(ok);
    raise(SIGSEGV);
    if (resethand_calls != 1)
        _exit(1);
    struct Env e = env_new(true);
    if (call(&e, e.p_unmapped) != 0 || !lfi_ctx_fault_status(e.ctx))
        _exit(1);
    _exit(42);
}

static void
recovery_without_handlers(void)
{
    struct Env e = env_new(true);
    call(&e, e.p_unmapped);
}

static void *
fault_without_altstack(void *arg)
{
    struct Env *e = arg;
    LFI_INVOKE(e->box, &e->ctx, e->p_unmapped, int, (int, int), 1, 2);
    return NULL;
}

// A thread without an alternate signal stack takes the signal on the sandbox
// stack, so the fault is not recovered.
static void
recovery_without_altstack(void)
{
    struct Env e = env_new(true);
    pthread_t t;
    pthread_create(&t, NULL, fault_without_altstack, &e);
    pthread_join(t, NULL);
}

static void
host_trap_with_recovery(void)
{
    struct Env e = env_new(true);
    (void) e;
    // A trap in the host is not recovered, even where the trapping
    // instruction does not run again.
#if defined(LFI_ARCH_X64)
    __asm__ volatile("int3");
#elif defined(LFI_ARCH_ARM64)
    __asm__ volatile("brk #0");
#endif
}

static void
host_fault_with_recovery(void)
{
    struct Env e = env_new(true);
    call(&e, e.p_unmapped);
    assert(lfi_box_faulted(e.box, NULL));
    // A fault in the host is not recovered.
    volatile uintptr_t addr = 8;
    *(volatile int *) addr = 1;
}

int
main(void)
{
    size_t pagesize = getpagesize();
    engine = lfi_new(
        (struct LFIOptions) {
            .boxsize = gb(4),
            .pagesize = pagesize,
        },
        1);
    assert(engine);

    struct sigaction sa = { 0 };
    sa.sa_sigaction = host_handler;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    int r = sigaction(SIGSEGV, &sa, NULL);
    assert(r == 0);

    // Without recovery, a sandbox fault still terminates the process.
    assert(child_signal(fault_without_recovery) == SIGSEGV);

    // Enabling recovery installs no handlers, so faults still terminate the
    // process unless a handler passes them to lfi_handle_signal.
    assert(child_signal(recovery_without_handlers) == SIGSEGV);
    int code;
    assert(child_status(recover_with_own_handler, &code) == 0 && code == 42);
    assert(child_signal(chain_resethand) == SIGSEGV);
    assert(child_status(recover_after_resethand, &code) == 0 && code == 42);
    assert(child_signal(chain_default_siginfo) == SIGTRAP);

    // The remaining tests use the runtime's handlers, which pass on signals
    // to the handler installed before them.
    bool installed = lfi_install_fault_handlers();
    assert(installed);
    assert(lfi_install_fault_handlers());

    // A fault in sandbox code ends the invocation. The box stays faulted and
    // is not entered again.
    {
        struct Env e = env_new(true);
        assert(add(&e, 10, 32) == 42);
        assert(!lfi_ctx_fault_status(e.ctx));
        assert(!lfi_box_faulted(e.box, NULL));

        uint64_t sp = sandbox_sp(e.ctx);
        int x = call(&e, e.p_unmapped);
        assert(x == 0);
        assert(lfi_ctx_fault_status(e.ctx));
        assert(!lfi_ctx_abort_cb_status(e.ctx));
        assert(check_signal_fault(&e, SIGSEGV) == e.p_unmapped);
        assert(sandbox_sp(e.ctx) == sp);

        // Entry is refused, repeatedly.
        for (int i = 0; i < 100; i++) {
            assert(add(&e, 10, 32) == 0);
            assert(lfi_ctx_fault_status(e.ctx));
            assert(sandbox_sp(e.ctx) == sp);
        }

        // Signals that the sandbox did not cause go to the handler that was
        // installed before.
        raise(SIGSEGV);
        assert(host_raised == SIGSEGV);
        env_free(&e);
    }

    // Faults in different boxes are independent.
    {
        struct Env a = env_new(true);
        struct Env b = env_new(true);
        assert(call(&a, a.p_unmapped) == 0);
        assert(lfi_box_faulted(a.box, NULL));
        assert(!lfi_box_faulted(b.box, NULL));
        assert(add(&b, 1, 2) == 3);
        env_free(&a);
        env_free(&b);
    }

    // A trap in the runtime's handler for unsupported runtime calls.
    {
        struct Env e = env_new(true);
        assert(call(&e, e.p_badrt) == 0);
        assert(lfi_ctx_fault_status(e.ctx));
        uintptr_t pc = check_signal_fault(&e, TRAP_SIGNAL);
        // The fault is in the runtime, not the sandbox.
        assert(!lfi_box_ptrvalid(e.box, pc));
        env_free(&e);
    }

    // A stack overflow, which is only recoverable on the alternate signal
    // stack.
    {
        struct Env e = env_new(true);
        uint64_t sp = sandbox_sp(e.ctx);
        assert(call(&e, e.p_recurse) == 0);
        assert(lfi_ctx_fault_status(e.ctx));
        check_signal_fault(&e, SIGSEGV);
        assert(sandbox_sp(e.ctx) == sp);
        env_free(&e);
    }

    // A fault in an invocation made from a callback also ends the invocation
    // that made the callback.
    {
        struct Env e = env_new(true);
        cur = &e;
        void *cb = lfi_box_register_cb(e.box, (void *) nested_fault_cb);
        assert(cb);
        uint64_t sp = sandbox_sp(e.ctx);
        int x = LFI_INVOKE(e.box, &e.ctx, e.p_cb, int, (int (*)(int), int), cb,
            5);
        assert(x == 0);
        assert(lfi_ctx_fault_status(e.ctx));
        assert(sandbox_sp(e.ctx) == sp);
        env_free(&e);
    }

    // A callback returns after another context faulted the box. The
    // invocation that made the callback ends as faulted.
    {
        struct Env e = env_new(true);
        cur = &e;
        other_ctx = ctx_with_stack(e.box);
        void *cb = lfi_box_register_cb(e.box, (void *) other_fault_cb);
        assert(cb);
        int x = LFI_INVOKE(e.box, &e.ctx, e.p_cb, int, (int (*)(int), int), cb,
            5);
        assert(x == 0);
        assert(lfi_ctx_fault_status(e.ctx));
        lfi_ctx_free(other_ctx);
        env_free(&e);
    }

    // A struct callback, and the struct trampoline into a faulted box.
    {
        struct Env e = env_new(true);
        cur = &e;
        void *cb = lfi_box_register_cb_struct(e.box, (void *) struct_fault_cb);
        assert(cb);
        int x = LFI_INVOKE(e.box, &e.ctx, e.p_cb, int, (void (*)(void), int),
            cb, 5);
        assert(x == 0);
        assert(lfi_ctx_fault_status(e.ctx));
        set_args(e.ctx, 10, 32);
        struct_ret(e.ctx, 99);
        lfi_set_invoke_info(&e.ctx, e.p_add, e.box);
        lfi_trampoline_struct();
        assert(struct_result(e.ctx) == 0);
        assert(lfi_ctx_fault_status(e.ctx));
        env_free(&e);
    }

    // Same, with the callback also asking to abort: the fault wins.
    {
        struct Env e = env_new(true);
        cur = &e;
        void *cb = lfi_box_register_cb(e.box, (void *) nested_fault_abort_cb);
        assert(cb);
        int x = LFI_INVOKE(e.box, &e.ctx, e.p_cb, int, (int (*)(int), int), cb,
            5);
        assert(x == 0);
        assert(lfi_ctx_fault_status(e.ctx));
        assert(!lfi_ctx_abort_cb_status(e.ctx));
        env_free(&e);
    }

    // A fault ends lfi_ctx_run with 128 plus the signal number.
    {
        struct Env e = env_new(true);
        int code = lfi_ctx_run(e.ctx, lfi_box_info(e.box).base);
        assert(code == 128 + SIGSEGV);
        assert(lfi_ctx_fault_status(e.ctx));
        check_signal_fault(&e, SIGSEGV);
        env_free(&e);
    }

    // A fault restores the host's FP control state, for invocations and runs.
    {
        assert(fegetround() == FE_TONEAREST);
        struct Env e = env_new(true);
        set_sandbox_rounding(e.ctx);
        assert(call(&e, e.p_unmapped) == 0);
        assert(fegetround() == FE_TONEAREST);
        env_free(&e);
        e = env_new(true);
        set_sandbox_rounding(e.ctx);
        assert(lfi_ctx_run(e.ctx, lfi_box_info(e.box).base) == 128 + SIGSEGV);
        assert(fegetround() == FE_TONEAREST);
        env_free(&e);
    }

    // Runtime code that touches the sandbox stack. On x86-64 the trampoline
    // pushes the return address there, and a callback pops it, so both fault
    // when the sandbox stack pointer is unmapped. Arm64 does neither.
    {
        struct Env e = env_new(true);
#if defined(LFI_ARCH_X64)
        lfi_ctx_regs(e.ctx)->rsp = e.p_unmapped + 64;
        assert(add(&e, 1, 2) == 0);
        assert(lfi_ctx_fault_status(e.ctx));
        assert(check_signal_fault(&e, SIGSEGV) ==
            (uintptr_t) lfi_fault_site_tramp);
#else
        lfi_ctx_regs(e.ctx)->sp = e.p_unmapped + 64;
        assert(add(&e, 1, 2) == 3);
        assert(!lfi_box_faulted(e.box, NULL));
#endif
        env_free(&e);
    }
    {
        struct Env e = env_new(true);
        cur = &e;
        void *cb = lfi_box_register_cb(e.box, (void *) bad_sp_cb);
        assert(cb);
        int x = LFI_INVOKE(e.box, &e.ctx, e.p_cb, int, (int (*)(int), int), cb,
            5);
#if defined(LFI_ARCH_X64)
        assert(x == 0);
        assert(lfi_ctx_fault_status(e.ctx));
        assert(
            check_signal_fault(&e, SIGSEGV) == (uintptr_t) lfi_fault_site_cb0);
#else
        assert(x == 6);
        assert(!lfi_box_faulted(e.box, NULL));
#endif
        env_free(&e);
    }

    // Several contexts faulting the same box at once.
    for (int round = 0; round < 50; round++) {
        struct Env e = env_new(true);
        pthread_barrier_t barrier;
        pthread_barrier_init(&barrier, NULL, NTHREADS);
        struct RaceArg args[NTHREADS];
        pthread_t threads[NTHREADS];
        for (int i = 0; i < NTHREADS; i++) {
            args[i] = (struct RaceArg) {
                .e = &e,
                .ctx = ctx_with_stack(e.box),
                .barrier = &barrier,
                .result = -1,
            };
            pthread_create(&threads[i], NULL, race_thread, &args[i]);
        }
        for (int i = 0; i < NTHREADS; i++) {
            pthread_join(threads[i], NULL);
            assert(args[i].result == 0 && args[i].fault_status);
            lfi_ctx_free(args[i].ctx);
        }
        check_signal_fault(&e, SIGSEGV);
        pthread_barrier_destroy(&barrier);
        env_free(&e);
    }

    // A runtime call handler can end an invocation, or a run, as faulted.
    lfi_sys_handler(engine, sys_exit_handler);
    {
        struct Env e = env_new(true);
        assert(call(&e, e.p_sys) == 0);
        assert(lfi_ctx_fault_status(e.ctx));
        struct LFIFaultInfo info;
        assert(lfi_box_faulted(e.box, &info));
        assert(info.kind == LFI_FAULT_EXIT && info.code == 7);
        assert(sys_calls == 1);
        // The box is not entered again, so the handler does not run again.
        assert(call(&e, e.p_sys) == 0);
        assert(sys_calls == 1);
        assert(lfi_ctx_run(e.ctx, e.p_sys) == 7);
        assert(lfi_ctx_fault_status(e.ctx));
        assert(sys_calls == 1);
        env_free(&e);
    }
    {
        struct Env e = env_new(true);
        int code = lfi_ctx_run(e.ctx, e.p_sys);
        assert(code == 7);
        assert(lfi_ctx_fault_status(e.ctx));
        env_free(&e);
    }
    {
        // A fault in an invocation made from a callback under lfi_ctx_run
        // ends the run when the callback returns, before the sandbox makes
        // its system call.
        struct Env e = env_new(true);
        cur = &e;
        sys_calls = 0;
        void *cb = lfi_box_register_cb(e.box, (void *) nested_fault_cb);
        assert(cb);
        set_args(e.ctx, (uint64_t) cb, 5);
        int code = lfi_ctx_run(e.ctx, e.p_cbsys);
        // The run reports the sandbox's first fault.
        assert(code == 128 + SIGSEGV);
        assert(lfi_ctx_fault_status(e.ctx));
        assert(sys_calls == 0);
        env_free(&e);
    }
    {
        // A callback made by lfi_ctx_run returns after another context
        // faulted the box, which ends the run.
        struct Env e = env_new(true);
        cur = &e;
        sys_calls = 0;
        other_ctx = ctx_with_stack(e.box);
        void *cb = lfi_box_register_cb(e.box, (void *) other_fault_cb);
        assert(cb);
        set_args(e.ctx, (uint64_t) cb, 5);
        int code = lfi_ctx_run(e.ctx, e.p_cbsys);
        assert(code == 128 + SIGSEGV);
        assert(lfi_ctx_fault_status(e.ctx));
        assert(sys_calls == 0);
        lfi_ctx_free(other_ctx);
        env_free(&e);
    }
    {
        // Two levels of callbacks under lfi_ctx_run. The fault ends the
        // invocation made from the outer callback, and then the run.
        struct Env e = env_new(true);
        cur = &e;
        cb_inner = lfi_box_register_cb(e.box, (void *) nested_fault_cb);
        void *cb = lfi_box_register_cb(e.box, (void *) outer_cb);
        assert(cb_inner && cb);
        set_args(e.ctx, (uint64_t) cb, 5);
        outer_result = -1;
        int code = lfi_ctx_run(e.ctx, e.p_cb);
        assert(code == 128 + SIGSEGV);
        assert(lfi_ctx_fault_status(e.ctx));
        assert(outer_result == 0);
        env_free(&e);
    }
    {
        // Without recovery, lfi_ctx_fault does nothing.
        struct Env e = env_new(false);
        int code = lfi_ctx_run(e.ctx, e.p_sys);
        assert(code == 99);
        assert(!lfi_ctx_fault_status(e.ctx));
        assert(!lfi_box_faulted(e.box, NULL));
        env_free(&e);
    }

    // Faults in the host are passed on, even once a box has faulted.
    assert(child_signal(host_fault_with_recovery) == SIGSEGV);
    assert(child_signal(host_trap_with_recovery) == SIGTRAP);
    assert(child_signal(recovery_without_altstack) == SIGSEGV);

    lfi_free(engine);

    printf("OK\n");
    return 0;
}
