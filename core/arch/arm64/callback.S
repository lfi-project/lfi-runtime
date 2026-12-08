#include "arch_asm.h"

.text

.macro zero_caller_regs
    // skip x0 and x1 because return value could be there.
    mov x2, #0
    mov x3, #0
    mov x4, #0
    mov x5, #0
    mov x6, #0
    mov x7, #0
    // skip x8 due to indirect result
    mov x9, #0
    // skip x10 (target)
    mov x11, #0
    mov x12, #0
    mov x13, #0
    mov x14, #0
    mov x15, #0
    mov x16, #0
    mov x17, #0
    // skip x18 because it is platform-reserved
    // skip v0 and v1 because return value could be there.
    movi v2.2D, #0
    movi v3.2D, #0
    movi v4.2D, #0
    movi v5.2D, #0
    movi v6.2D, #0
    movi v7.2D, #0
    mov v8.d[1], xzr
    mov v9.d[1], xzr
    mov v10.d[1], xzr
    mov v11.d[1], xzr
    mov v12.d[1], xzr
    mov v13.d[1], xzr
    mov v14.d[1], xzr
    mov v15.d[1], xzr
    movi v16.2D, #0
    movi v17.2D, #0
    movi v18.2D, #0
    movi v19.2D, #0
    movi v20.2D, #0
    movi v21.2D, #0
    movi v22.2D, #0
    movi v23.2D, #0
    movi v24.2D, #0
    movi v25.2D, #0
    movi v26.2D, #0
    movi v27.2D, #0
    movi v28.2D, #0
    movi v29.2D, #0
    movi v30.2D, #0
    movi v31.2D, #0
    // zero integer and fp flags
    ands xzr, xzr, xzr
    msr fpsr, xzr
.endm

.macro lfi_callback_gen with_struct
    // The callback entry loads the target into REG_BASE so a sandbox that
    // branches past the load cannot control the trampoline's branch target.
    // Recover the target into x16 and restore REG_BASE from the context before
    // it is used for address masking.
    get_ctx x9
    mov x16, REG_BASE
    ldr REG_BASE, [x9, REGS_BASE]
    // reset REG_ADDR
    mov REG_ADDR, REG_BASE

.if \with_struct
    str x0, [x9, #REGS_X(0)]
    str x1, [x9, #REGS_X(1)]
    str x2, [x9, #REGS_X(2)]
    str x3, [x9, #REGS_X(3)]
    str x4, [x9, #REGS_X(4)]
    str x5, [x9, #REGS_X(5)]
    str x6, [x9, #REGS_X(6)]
    str x7, [x9, #REGS_X(7)]
    str x8, [x9, #REGS_X(8)]
    str d0, [x9, #REGS_V(0)]
    str d1, [x9, #REGS_V(1)]
    str d2, [x9, #REGS_V(2)]
    str d3, [x9, #REGS_V(3)]
    str d4, [x9, #REGS_V(4)]
    str d5, [x9, #REGS_V(5)]
    str d6, [x9, #REGS_V(6)]
    str d7, [x9, #REGS_V(7)]
.endif

    // Get current sandbox sp.
    mov x12, sp
    // Enable host sp.
    ldr x11, [x9, REGS_HOST_SP]
    mov sp, x11
    // Save previous sandbox sp and return address to stack.
    ldr x11, [x9, REGS_SP]
    stp x11, x30, [sp, #-16]!
    // Preserve the sandbox's callee-saved x22/x23.
    stp x22, x23, [sp, #-16]!
    // Save current sandbox sp to context.
    str x12, [x9, REGS_SP]
    fpctrl_exit x9, x10, x11
    fpctrl_push_host x9, x10

    // Save context pointer in callee-saved register.
    mov x22, x9
    // Reload host x18
    ldr x18, [x9, REGS_X(18)]
    mov x23, x18
    blr x16
    // Restore x18 and x9.
    mov x18, x23
    mov x9, x22
    fpctrl_pop_host x9, x10

.if \with_struct
    // Load the return value the callback stored in the context.
    ldr x0, [x9, #REGS_X(0)]
    ldr x1, [x9, #REGS_X(1)]
    ldr x8, [x9, #REGS_X(8)]
    ldr d0, [x9, #REGS_V(0)]
    ldr d1, [x9, #REGS_V(1)]
.endif

    // Check if abort_callback is set, or if another context faulted the box
    // while the callback ran, which aborts the same way as a fault on this
    // context.
    ldr x10, [x9, CTX_ABORT_CALLBACK]
    cbnz x10, 4f
    ldr x10, [x9, CTX_BOX]
    ldrb w10, [x10, #BOX_FAULTED]
    cbz w10, 1f
    mov x10, #ABORT_KIND_FAULT
    str x10, [x9, CTX_ABORT_CALLBACK]
4:

    // Point REGS_HOST_SP back at the host stack the trampoline saved.
    add x11, sp, #32
    str x11, [x9, REGS_HOST_SP]
    cmp x10, #ABORT_KIND_CB
    b.ne 2f
    // A callback abort applies once: return from the invocation, keeping the
    // callback's return value.
    str xzr, [x9, CTX_ABORT_CALLBACK]
    str x10, [x9, CTX_ABORT_STATUS]
    mov REG_BASE, x9
    b lfi_ret_abort
2:
    // A fault stays set (see ABORT_KIND_FAULT), and the invocation ends as
    // faulted. A callback made by lfi_ctx_run ends the run instead.
    mov x0, x9
    ldr x12, [x9, CTX_RUN_HOST_SP]
    cmp x11, x12
    b.eq 3f
    b lfi_fault_ret_host
3:
    b lfi_fault_end_run_cb
1:

    // Restore the sandbox's callee-saved x22/x23.
    ldp x22, x23, [sp], 16
    // Read previous sandbox sp and return address from stack.
    ldp x11, x30, [sp], 16
    // Read current sandbox sp from context.
    ldr x12, [x9, REGS_SP]
    // Restore previous sandbox sp in context.
    str x11, [x9, REGS_SP]
    // Restore the saved host sp.
    mov x11, sp
    str x11, [x9, REGS_HOST_SP]
    // Restore sp to current sandbox sp.
    mov sp, x12

    fpctrl_resume x9, x11, x12

#ifndef STORES_ONLY
    zero_caller_regs
#endif

    // Restore valid REG_ADDR
    mov REG_ADDR, REG_BASE

    add x30, REG_BASE, w30, uxtw
    ret
.endm

.p2align 4
.global lfi_callback
lfi_callback:
    bti jc
    lfi_callback_gen 0

.p2align 4
.global lfi_callback_struct
lfi_callback_struct:
    bti jc
    lfi_callback_gen 1

#ifndef __APPLE__
.section .note.GNU-stack,"",@progbits

// GNU property note for BTI and PAC support
.pushsection .note.gnu.property, "a"
.balign 8
.long 4           // namesz
.long 0x10        // descsz
.long 5           // type: NT_GNU_PROPERTY_TYPE_0
.asciz "GNU"      // name
.long 0xc0000000  // GNU_PROPERTY_AARCH64_FEATURE_1_AND
.long 4           // pr_datasz
.long 3           // GNU_PROPERTY_AARCH64_FEATURE_1_BTI | GNU_PROPERTY_AARCH64_FEATURE_1_PAC
.long 0           // padding
.popsection
#endif
