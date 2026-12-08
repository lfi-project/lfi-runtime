#include "hooks.h"
#include "sys/sys.h"

#include <stdatomic.h>
#include <stdlib.h>

void
thread_exit(struct LFILinuxThread *t, enum LFIExitKind kind, int code)
{
    // Publish the request before anything else, so a thread that reaches a
    // checkpoint while we are still unwinding sees it.
    if (kind == LFI_EXIT_PROCESS) {
        atomic_store_explicit(&t->proc->exit_code, code, memory_order_relaxed);
        atomic_store_explicit(&t->proc->terminating, true,
            memory_order_release);
    }

    // A context that the host entered through the trampoline cannot exit: the
    // host is waiting for its invocation to return. If recovery is enabled,
    // the sandbox is marked faulted and the invocation ends. The exception is
    // a thread that is being detached, which the sandbox exits to tear down.
    // A sandbox that asks to exit as a whole is treated as faulted too, and
    // any context leaving a faulted sandbox ends as faulted.
    bool invoked = (t->owner == LFI_THREAD_HOST || t->paused) && !t->detaching;
    if (invoked || kind == LFI_EXIT_PROCESS ||
        lfi_box_faulted(t->proc->box, NULL)) {
        struct LFIFaultInfo info = {
            .kind = LFI_FAULT_EXIT,
            .code = code,
        };
        lfi_ctx_fault(t->ctx, &info);
    }

    // The full configuration clears the thread's clear-child-tid address. It
    // also returns a host thread that attached itself through the trampoline
    // to the host, since that thread is not ours to terminate, so this only
    // returns for a host thread in the minimal runtime.
    full_thread_exit(t);

    if (t->owner == LFI_THREAD_HOST) {
        ERROR("sandbox tried to exit a context that was never entered to run");
        abort();
    }

    if (t->paused) {
        ERROR("sandbox tried to exit a context that has already paused");
        abort();
    }

    // Already exited.
    if (atomic_exchange_explicit(&t->exited, true, memory_order_acq_rel))
        abort();

    lfi_ctx_exit(t->ctx, code);
    __builtin_unreachable();
}

uintptr_t
sys_exit(struct LFILinuxThread *t, int code)
{
    thread_exit(t, LFI_EXIT_THREAD, code);
}
