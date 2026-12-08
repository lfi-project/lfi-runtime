#include "sys/sys.h"

#include <stdlib.h>

uintptr_t
sys_lfi_pause(struct LFILinuxThread *t)
{
    struct LFIFaultInfo info = { .kind = LFI_FAULT_RUNTIME };

    // Only a context entered with lfi_ctx_run can be handed back. With
    // recovery enabled, misuse marks the sandbox faulted instead.
    if (t->owner == LFI_THREAD_HOST) {
        lfi_ctx_fault(t->ctx, &info);
        ERROR("sandbox tried to pause a context that was never entered to run");
        abort();
    }

    // Pausing hands this context back to whoever entered it with lfi_ctx_run.
    // From then on it is entered through the trampoline.
    if (t->paused) {
        lfi_ctx_fault(t->ctx, &info);
        ERROR("sandbox paused a context that is already paused");
        abort();
    }
    t->paused = true;

    lfi_ctx_exit(t->ctx, 0);
    __builtin_unreachable();
}
