// Recovery from faults in sandbox code.
//
// When sandbox code faults, the kernel delivers a signal on the faulting
// thread (on its alternate signal stack). The handler decides whether the
// fault belongs to a sandbox with recovery enabled, and if so rewrites the
// interrupted register state so that returning from the handler resumes in a
// stub (lfi_fault_ret or lfi_fault_end_run) instead of at the faulting
// instruction. The stub restores the host's state and unwinds the innermost
// invocation exactly like an aborted callback does, so the host frames that
// called into the sandbox return normally. Redirecting the context rather
// than jumping out of the handler lets the kernel restore the signal mask and
// leave the alternate signal stack as usual.
//
// Attribution works in two steps:
//
// 1. The faulting pc must be inside a box with recovery enabled (looked up in
//    a registry that the handler can read without locks), or be one of a few
//    instructions in the runtime's transition code that touch sandbox memory
//    on the sandbox's behalf.
// 2. In both cases the context register (x25 / %r15) holds the running
//    context's ctxreg pointer: the verifier does not let sandbox code modify
//    it. The read-only struct Sys below the ctxreg array gives the context,
//    which is then checked against the register and the box.

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "arch_asm.h"
#include "core.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(__linux__) && (defined(LFI_ARCH_X64) || defined(LFI_ARCH_ARM64))
#define RECOVERY_SUPPORTED
#include <ucontext.h>
#elif defined(__APPLE__) && (defined(LFI_ARCH_X64) || defined(LFI_ARCH_ARM64))
// macOS declares ucontext_t and its machine context through <signal.h>.
#define RECOVERY_SUPPORTED
#endif

extern void
lfi_ctx_end(struct LFIContext *ctx, int val) __asm__("lfi_ctx_end");

int
fault_run_code(struct LFIBox *box)
{
    switch (box->fault_info.kind) {
    case LFI_FAULT_SIGNAL:
        return 128 + box->fault_info.signo;
    case LFI_FAULT_EXIT:
        return box->fault_info.code;
    default:
        return 128 + SIGABRT;
    }
}

void
lfi_fault_end_run_cb(struct LFIContext *ctx) __asm__("lfi_fault_end_run_cb");

// Ends the lfi_ctx_run on ctx as faulted. Called with the host's state loaded
// when a callback that the run made returns with a fault pending.
void
lfi_fault_end_run_cb(struct LFIContext *ctx)
{
    // The callback read the faulted flag without ordering, and the fault
    // information is read after it.
    atomic_load_explicit(&ctx->box->faulted, memory_order_acquire);
    ctx->run_faulted = true;
    lfi_ctx_end(ctx, fault_run_code(ctx->box));
}

#ifdef RECOVERY_SUPPORTED

// Defined in the architecture's trampoline.S and runtime.S.
extern void
lfi_fault_ret(struct LFIContext *ctx) __asm__("lfi_fault_ret");
extern void
lfi_fault_ret_host(struct LFIContext *ctx) __asm__("lfi_fault_ret_host");
extern void
lfi_fault_end_run(struct LFIContext *ctx, int val) __asm__("lfi_fault_end_run");
// Instructions in the runtime that fault because of the sandbox's state.
// Every one of them runs with the context register set up for the sandbox.
extern char lfi_fault_site_rtcall[] __asm__("lfi_fault_site_rtcall");
#if defined(LFI_ARCH_X64)
extern char lfi_fault_site_tramp[] __asm__("lfi_fault_site_tramp");
extern char lfi_fault_site_cb0[] __asm__("lfi_fault_site_cb0");
extern char lfi_fault_site_cb1[] __asm__("lfi_fault_site_cb1");
#ifdef HAVE_PKU
extern char lfi_fault_site_cbpku0[] __asm__("lfi_fault_site_cbpku0");
extern char lfi_fault_site_cbpku1[] __asm__("lfi_fault_site_cbpku1");
#endif
#endif

static bool
fault_site(uintptr_t pc)
{
    if (pc == (uintptr_t) lfi_fault_site_rtcall)
        return true;
#if defined(LFI_ARCH_X64)
    if (pc == (uintptr_t) lfi_fault_site_tramp ||
        pc == (uintptr_t) lfi_fault_site_cb0 ||
        pc == (uintptr_t) lfi_fault_site_cb1)
        return true;
#ifdef HAVE_PKU
    if (pc == (uintptr_t) lfi_fault_site_cbpku0 ||
        pc == (uintptr_t) lfi_fault_site_cbpku1)
        return true;
#endif
#endif
    return false;
}

// Access to the interrupted register state.

#if defined(__linux__) && defined(LFI_ARCH_X64)

static uintptr_t
uc_pc(ucontext_t *uc)
{
    return uc->uc_mcontext.gregs[REG_RIP];
}

static uintptr_t
uc_ctxreg(ucontext_t *uc)
{
    return uc->uc_mcontext.gregs[REG_R15];
}

static void
uc_resume(ucontext_t *uc, uintptr_t pc, uintptr_t a0, uintptr_t a1)
{
    uc->uc_mcontext.gregs[REG_RIP] = pc;
    uc->uc_mcontext.gregs[REG_RDI] = a0;
    uc->uc_mcontext.gregs[REG_RSI] = a1;
}

#elif defined(__linux__) && defined(LFI_ARCH_ARM64)

// PSTATE.BTYPE: cleared so that the resumed pc does not have to be a valid
// landing pad for whatever branch preceded the fault.
#define PSTATE_BTYPE_MASK 0xc00

static uintptr_t
uc_pc(ucontext_t *uc)
{
    return uc->uc_mcontext.pc;
}

static uintptr_t
uc_ctxreg(ucontext_t *uc)
{
    return uc->uc_mcontext.regs[25];
}

static void
uc_resume(ucontext_t *uc, uintptr_t pc, uintptr_t a0, uintptr_t a1)
{
    uc->uc_mcontext.pc = pc;
    uc->uc_mcontext.regs[0] = a0;
    uc->uc_mcontext.regs[1] = a1;
    uc->uc_mcontext.pstate &= ~(uint64_t) PSTATE_BTYPE_MASK;
}

#elif defined(__APPLE__) && defined(LFI_ARCH_X64)

static uintptr_t
uc_pc(ucontext_t *uc)
{
    return uc->uc_mcontext->__ss.__rip;
}

static uintptr_t
uc_ctxreg(ucontext_t *uc)
{
    return uc->uc_mcontext->__ss.__r15;
}

static void
uc_resume(ucontext_t *uc, uintptr_t pc, uintptr_t a0, uintptr_t a1)
{
    uc->uc_mcontext->__ss.__rip = pc;
    uc->uc_mcontext->__ss.__rdi = a0;
    uc->uc_mcontext->__ss.__rsi = a1;
}

#elif defined(__APPLE__) && defined(LFI_ARCH_ARM64)

#define PSTATE_BTYPE_MASK 0xc00

static uintptr_t
uc_pc(ucontext_t *uc)
{
    return uc->uc_mcontext->__ss.__pc;
}

static uintptr_t
uc_ctxreg(ucontext_t *uc)
{
    return uc->uc_mcontext->__ss.__x[25];
}

static void
uc_resume(ucontext_t *uc, uintptr_t pc, uintptr_t a0, uintptr_t a1)
{
    uc->uc_mcontext->__ss.__pc = pc;
    uc->uc_mcontext->__ss.__x[0] = a0;
    uc->uc_mcontext->__ss.__x[1] = a1;
    uc->uc_mcontext->__ss.__cpsr &= ~(uint32_t) PSTATE_BTYPE_MASK;
}

#endif

static inline void
cpu_relax(void)
{
#if defined(LFI_ARCH_X64)
    __asm__ volatile("pause");
#elif defined(LFI_ARCH_ARM64)
    __asm__ volatile("yield");
#endif
}

// Registry of boxes with recovery enabled.
//
// The signal handler reads it without locks, so slots live in chunks that are
// never freed, and a box's range is published before the box pointer.
// Writers serialize on registry_lk. The registry only says whether a pc is
// inside some recoverable box, and the box itself is then found through the
// running context.

#define REGISTRY_SLOTS 64

struct RegistrySlot {
    _Atomic(struct LFIBox *) box;
    _Atomic(uintptr_t) base;
    _Atomic(size_t) size;
};

struct RegistryChunk {
    struct RegistrySlot slots[REGISTRY_SLOTS];
    _Atomic(struct RegistryChunk *) next;
};

static struct RegistryChunk registry;
static pthread_mutex_t registry_lk = PTHREAD_MUTEX_INITIALIZER;

// Must be called with registry_lk held.
static bool
registry_add(struct LFIBox *box)
{
    struct RegistryChunk *c = &registry;
    for (;;) {
        for (size_t i = 0; i < REGISTRY_SLOTS; i++) {
            struct RegistrySlot *s = &c->slots[i];
            if (atomic_load_explicit(&s->box, memory_order_relaxed))
                continue;
            atomic_store_explicit(&s->base, box->base, memory_order_relaxed);
            atomic_store_explicit(&s->size, box->size, memory_order_relaxed);
            atomic_store_explicit(&s->box, box, memory_order_release);
            return true;
        }
        struct RegistryChunk *next = atomic_load_explicit(&c->next,
            memory_order_relaxed);
        if (!next) {
            next = calloc(1, sizeof(*next));
            if (!next)
                return false;
            atomic_store_explicit(&c->next, next, memory_order_release);
        }
        c = next;
    }
}

// Must be called with registry_lk held.
static void
registry_remove(struct LFIBox *box)
{
    for (struct RegistryChunk *c = &registry; c;
         c = atomic_load_explicit(&c->next, memory_order_relaxed)) {
        for (size_t i = 0; i < REGISTRY_SLOTS; i++) {
            struct RegistrySlot *s = &c->slots[i];
            if (atomic_load_explicit(&s->box, memory_order_relaxed) == box) {
                atomic_store_explicit(&s->box, NULL, memory_order_release);
                return;
            }
        }
    }
}

// Async-signal-safe.
static bool
registry_contains(uintptr_t pc)
{
    for (struct RegistryChunk *c = &registry; c;
         c = atomic_load_explicit(&c->next, memory_order_acquire)) {
        for (size_t i = 0; i < REGISTRY_SLOTS; i++) {
            struct RegistrySlot *s = &c->slots[i];
            if (!atomic_load_explicit(&s->box, memory_order_acquire))
                continue;
            uintptr_t base = atomic_load_explicit(&s->base,
                memory_order_relaxed);
            size_t size = atomic_load_explicit(&s->size, memory_order_relaxed);
            if (pc - base < size)
                return true;
        }
    }
    return false;
}

// Records the first fault of a box, and returns whether this was it.
// Async-signal-safe. Once this returns, the box reads as faulted with its
// fault information filled in, even if another context recorded the fault,
// so that a caller that sees its invocation end in a fault also sees the box
// as faulted.
static bool
record_fault(struct LFIBox *box, const struct LFIFaultInfo *info)
{
    bool claimed = false;
    if (atomic_compare_exchange_strong_explicit(&box->fault_claimed, &claimed,
            true, memory_order_acq_rel, memory_order_relaxed)) {
        box->fault_info = *info;
        atomic_store_explicit(&box->faulted, 1, memory_order_release);
        return true;
    }
    while (!atomic_load_explicit(&box->faulted, memory_order_acquire))
        cpu_relax();
    return false;
}

// Whether the innermost frame on ctx is an lfi_ctx_run rather than an
// invocation, which may be nested inside the run through a callback.
static bool
unwinds_run(struct LFIContext *ctx)
{
    return ctx->in_ctx_run && ctx->regs.host_sp == ctx->run_host_sp;
}

// Minimal async-signal-safe logging for the signal handler.

struct LogBuf {
    char data[160];
    size_t len;
};

static void
log_str(struct LogBuf *b, const char *s)
{
    while (*s && b->len < sizeof(b->data))
        b->data[b->len++] = *s++;
}

static void
log_num(struct LogBuf *b, uint64_t v, unsigned base)
{
    char tmp[24];
    size_t n = 0;
    do {
        tmp[n++] = "0123456789abcdef"[v % base];
        v /= base;
    } while (v != 0);
    if (base == 16)
        log_str(b, "0x");
    while (n > 0 && b->len < sizeof(b->data))
        b->data[b->len++] = tmp[--n];
}

static void
log_signal_fault(const struct LFIFaultInfo *info)
{
    struct LogBuf b = { .len = 0 };
    log_str(&b, "[" LOG_TAG "] recovering from sandbox fault: signal ");
    log_num(&b, (uint64_t) info->signo, 10);
    log_str(&b, " at pc ");
    log_num(&b, info->pc, 16);
    log_str(&b, ", address ");
    log_num(&b, info->addr, 16);
    log_str(&b, "\n");
    ssize_t r = write(STDERR_FILENO, b.data, b.len);
    (void) r;
}

EXPORT bool
lfi_handle_signal(int sig, siginfo_t *si, void *ucontext)
{
    switch (sig) {
    case SIGSEGV:
    case SIGBUS:
    case SIGILL:
    case SIGFPE:
    case SIGTRAP:
        break;
    default:
        return false;
    }
    // Only faults raised by an instruction are recovered: a signal sent with
    // kill or raise is not the sandbox's doing.
    if (!si || si->si_code <= 0 || !ucontext)
        return false;

    ucontext_t *uc = ucontext;
    uintptr_t pc = uc_pc(uc);
    bool site = fault_site(pc);
    if (!site && !registry_contains(pc))
        return false;

    // The ctxreg array starts on a page boundary.
    uintptr_t ctxreg = uc_ctxreg(uc);
    if (ctxreg == 0 || ctxreg % 4096 != 0)
        return false;

    // The context block is protected by the box's key.
    pku_host_access();

    struct LFIContext *ctx = *(struct LFIContext **) (ctxreg + SYS_CTX_OFFSET);
    if (!ctx || (uintptr_t) ctx->ctxreg != ctxreg)
        return false;
    struct LFIBox *box = ctx->box;
    if (!atomic_load_explicit(&box->recover, memory_order_acquire))
        return false;
    if (!site && pc - box->base >= box->size)
        return false;
    // Without an alternate signal stack the handler runs on the sandbox
    // stack, where other sandbox threads could modify the interrupted state
    // before it is resumed.
    if ((uintptr_t) ucontext - box->base < box->size)
        return false;

    struct LFIFaultInfo info = {
        .kind = LFI_FAULT_SIGNAL,
        .signo = sig,
        .code = si->si_code,
        .pc = pc,
        .addr = (uintptr_t) si->si_addr,
    };
    record_fault(box, &info);
    if (box->engine->opts.verbose)
        log_signal_fault(&info);

    // Enclosing callbacks on this context abort when they return.
    ctx->abort_callback = ABORT_KIND_FAULT;
    if (unwinds_run(ctx)) {
        ctx->run_faulted = true;
        uc_resume(uc, (uintptr_t) lfi_fault_end_run, (uintptr_t) ctx,
            (uintptr_t) fault_run_code(box));
    } else {
        uc_resume(uc, (uintptr_t) lfi_fault_ret, (uintptr_t) ctx, 0);
    }
    return true;
}

// The handlers that lfi_install_fault_handlers installs.

static const int fault_signals[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP };
#define NFAULT_SIGNALS (sizeof(fault_signals) / sizeof(fault_signals[0]))

// The handlers that were installed before ours, which we pass every signal we
// do not handle to.
static struct sigaction prev_actions[NFAULT_SIGNALS];

static pthread_once_t install_once = PTHREAD_ONCE_INIT;
static bool installed;

static void
set_default(int sig)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, NULL);
}

// Set once a previous handler installed with SA_RESETHAND has been passed a
// signal. The reset is emulated here rather than applied to the process, which
// would remove our handler.
static _Atomic(bool) prev_reset[NFAULT_SIGNALS];

static void
chain(int sig, siginfo_t *si, void *ucontext)
{
    size_t i = 0;
    while (i < NFAULT_SIGNALS && fault_signals[i] != sig)
        i++;
    if (i == NFAULT_SIGNALS)
        return;
    struct sigaction *prev = &prev_actions[i];

    // After its first signal, a previous SA_RESETHAND handler is replaced by
    // the default action.
    if ((prev->sa_flags & SA_RESETHAND) &&
        atomic_exchange_explicit(&prev_reset[i], true, memory_order_relaxed)) {
        set_default(sig);
        raise(sig);
        return;
    }

    // Signals are re-raised with the default action rather than left to fault
    // again on return, since some (such as SIGTRAP from int3) do not repeat.
    // The re-raised signal arrives once this handler returns and unblocks it,
    // with the interrupted state of the original one.
    // SIG_DFL and SIG_IGN may come with SA_SIGINFO set, such as after an
    // SA_RESETHAND handler has run.
    if (prev->sa_handler == SIG_IGN) {
        // The kernel does not let a fault be ignored.
        if (si && si->si_code > 0) {
            set_default(sig);
            raise(sig);
        }
    } else if (prev->sa_handler == SIG_DFL) {
        set_default(sig);
        raise(sig);
    } else if (prev->sa_flags & SA_SIGINFO) {
        prev->sa_sigaction(sig, si, ucontext);
    } else {
        prev->sa_handler(sig);
    }
}

static void
fault_handler(int sig, siginfo_t *si, void *ucontext)
{
    int saved_errno = errno;
    if (!lfi_handle_signal(sig, si, ucontext))
        chain(sig, si, ucontext);
    errno = saved_errno;
}

static void
install(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = fault_handler;
    // The sandbox stack may be the reason for the fault, and must not hold
    // the host's signal frame anyway.
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    // Nothing interrupts the handler, so that nothing can wait on a fault
    // record it is in the middle of.
    sigfillset(&sa.sa_mask);

    for (size_t i = 0; i < NFAULT_SIGNALS; i++) {
        // Read the previous handler before installing ours, since another
        // thread can take the signal as soon as ours is installed, and
        // installing writes the previous handler only afterwards. Installing
        // then writes it again, in case it changed in between.
        if (sigaction(fault_signals[i], NULL, &prev_actions[i]) != 0 ||
            sigaction(fault_signals[i], &sa, &prev_actions[i]) != 0) {
            while (i-- > 0)
                sigaction(fault_signals[i], &prev_actions[i], NULL);
            return;
        }
    }
    installed = true;
}

EXPORT bool
lfi_install_fault_handlers(void)
{
    pthread_once(&install_once, install);
    if (!installed) {
        lfi_error = LFI_ERR_SIGNAL;
        return false;
    }
    return true;
}

EXPORT bool
lfi_box_enable_recovery(struct LFIBox *box)
{
    // Threads that enter through lfi_ctx_run or lfi_clone get an alternate
    // signal stack, but the thread enabling recovery often calls in directly.
    lfi_init_sigaltstack(box->engine);

    pthread_mutex_lock(&registry_lk);
    bool ok = true;
    if (!atomic_load_explicit(&box->recover, memory_order_relaxed)) {
        ok = registry_add(box);
        if (ok)
            atomic_store_explicit(&box->recover, true, memory_order_release);
    }
    pthread_mutex_unlock(&registry_lk);
    if (!ok)
        lfi_error = LFI_ERR_ALLOC;
    return ok;
}

void
fault_box_unregister(struct LFIBox *box)
{
    if (!atomic_load_explicit(&box->recover, memory_order_acquire))
        return;
    pthread_mutex_lock(&registry_lk);
    registry_remove(box);
    pthread_mutex_unlock(&registry_lk);
}

EXPORT void
lfi_ctx_fault(struct LFIContext *ctx, const struct LFIFaultInfo *info)
{
    struct LFIBox *box = ctx->box;
    if (!atomic_load_explicit(&box->recover, memory_order_acquire))
        return;

    // A signal handler on this thread that faulted in the same box would wait
    // for this record to finish forever.
    sigset_t all, old;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &old);
    bool first = record_fault(box, info);
    pthread_sigmask(SIG_SETMASK, &old, NULL);

    if (first)
        LOG(box->engine, "recovering from sandbox fault: %s, code %d",
            info->kind == LFI_FAULT_EXIT ? "exit" : "runtime error",
            info->code);
    else
        LOG(box->engine, "leaving faulted sandbox");

    // Enclosing callbacks on this context abort when they return.
    ctx->abort_callback = ABORT_KIND_FAULT;
    if (unwinds_run(ctx)) {
        ctx->run_faulted = true;
        lfi_ctx_end(ctx, fault_run_code(box));
    } else {
        lfi_fault_ret_host(ctx);
    }
    __builtin_unreachable();
}

#else

EXPORT bool
lfi_handle_signal(int sig, siginfo_t *si, void *ucontext)
{
    (void) sig, (void) si, (void) ucontext;
    return false;
}

static bool
unsupported(void)
{
    lfi_error = LFI_ERR_UNSUPPORTED;
    lfi_error_desc = xasprintf("fault recovery is not supported on this "
                               "platform");
    return false;
}

EXPORT bool
lfi_install_fault_handlers(void)
{
    return unsupported();
}

EXPORT bool
lfi_box_enable_recovery(struct LFIBox *box)
{
    (void) box;
    return unsupported();
}

void
fault_box_unregister(struct LFIBox *box)
{
    (void) box;
}

EXPORT void
lfi_ctx_fault(struct LFIContext *ctx, const struct LFIFaultInfo *info)
{
    (void) ctx, (void) info;
}

#endif

EXPORT bool
lfi_box_recovery_enabled(struct LFIBox *box)
{
    return atomic_load_explicit(&box->recover, memory_order_acquire);
}

EXPORT bool
lfi_box_faulted(struct LFIBox *box, struct LFIFaultInfo *info)
{
    if (!atomic_load_explicit(&box->faulted, memory_order_acquire))
        return false;
    if (info)
        *info = box->fault_info;
    return true;
}
