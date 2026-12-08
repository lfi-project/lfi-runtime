#include "arch_asm.h"

.text

.macro zero_caller_regs
    // Skip %rax and %rdx (return registers).
    xorq %rdi, %rdi
    xorq %rcx, %rcx
    xorq %rsi, %rsi
    xorq %r8, %r8
    xorq %r9, %r9
    // Skip %xmm0 and %xmm1 (return registers).
    xorps %xmm2, %xmm2
    xorps %xmm3, %xmm3
    xorps %xmm4, %xmm4
    xorps %xmm5, %xmm5
    xorps %xmm6, %xmm6
    xorps %xmm7, %xmm7
    xorps %xmm8, %xmm8
    xorps %xmm9, %xmm9
    xorps %xmm10, %xmm10
    xorps %xmm11, %xmm11
    xorps %xmm12, %xmm12
    xorps %xmm13, %xmm13
    xorps %xmm14, %xmm14
    xorps %xmm15, %xmm15
.endm

.macro lfi_callback_gen with_struct
    // Entrypoint for callbacks, with the target in %r10.
#ifdef HAVE_PKU
    // This push faults if the sandbox called back with its stack pointer at
    // an unmapped address, which the fault handler recovers from on behalf of
    // the sandbox.
.global lfi_fault_site_cbpku\with_struct
lfi_fault_site_cbpku\with_struct:
    pushq %rcx
    movq %rdx, %r11
    pku_all_access
    movq %r11, %rdx
    popq %rcx
#endif

    get_ctx %r11
    // Swap the sandbox/host stacks. The sandbox stack won't remain in the
    // REGS_HOST_SP spot for long because we'll restore the saved host stack on
    // the way out.
    xchg REGS_HOST_SP(%r11), %rsp
    // Save %r12 to use as temp.
    pushq %r12
    // Move sandbox stack pointer (xchged earlier) to %r12.
    movq REGS_HOST_SP(%r11), %r12
    // Push old sandbox stack pointer to stack.
    pushq REGS_RSP(%r11)
    // Save current sandbox stack pointer.
    movq %r12, REGS_RSP(%r11)
    fpctrl_exit %r11

.if \with_struct
    movq %rdi, REGS_RDI(%r11)
    movq %rsi, REGS_RSI(%r11)
    movq %rdx, REGS_RDX(%r11)
    movq %rcx, REGS_RCX(%r11)
    movq %r8, REGS_R8(%r11)
    movq %r9, REGS_R9(%r11)
    movdqu %xmm0, REGS_XMM(0)(%r11)
    movdqu %xmm1, REGS_XMM(1)(%r11)
    movdqu %xmm2, REGS_XMM(2)(%r11)
    movdqu %xmm3, REGS_XMM(3)(%r11)
    movdqu %xmm4, REGS_XMM(4)(%r11)
    movdqu %xmm5, REGS_XMM(5)(%r11)
    movdqu %xmm6, REGS_XMM(6)(%r11)
    movdqu %xmm7, REGS_XMM(7)(%r11)
.endif

    fpctrl_push_host %r11
    // Save %r11 across the call (and stack alignment).
    pushq %r11
    cld
    callq *%r10
    popq %r11
    fpctrl_pop_host %r11

.if \with_struct
    // Load the return value the callback stored in the context.
    movq REGS_RAX(%r11), %rax
    movq REGS_RDX(%r11), %rdx
    movdqu REGS_XMM(0)(%r11), %xmm0
    movdqu REGS_XMM(1)(%r11), %xmm1
.endif

    // Check if abort_callback is set, or if another context faulted the box
    // while the callback ran, which aborts the same way as a fault on this
    // context.
    movq CTX_ABORT_CALLBACK(%r11), %r10
    testq %r10, %r10
    jnz 4f
    movq CTX_BOX(%r11), %r10
    cmpb $0, BOX_FAULTED(%r10)
    je 1f
    movq $ABORT_KIND_FAULT, %r10
    movq %r10, CTX_ABORT_CALLBACK(%r11)
4:

    // Drop the two words this callback pushed (old sandbox %rsp and saved
    // %r12) so %rsp is back at the host stack the trampoline saved, and record
    // it in REGS_HOST_SP.
    addq $16, %rsp
    movq %rsp, REGS_HOST_SP(%r11)
    movq %r11, %rdi
    cmpq $ABORT_KIND_CB, %r10
    jne 2f
    // A callback abort applies once and keeps the callback's return value.
    movq $0, CTX_ABORT_CALLBACK(%r11)
    movq $ABORT_KIND_CB, CTX_ABORT_STATUS(%r11)
    // lfi_ret_abort does not return here.
    jmp lfi_ret_abort
2:
    // A fault stays set (see ABORT_KIND_FAULT), and the invocation ends as
    // faulted. A callback made by lfi_ctx_run ends the run instead.
    cmpq CTX_RUN_HOST_SP(%r11), %rsp
    je 3f
    jmp lfi_fault_ret_host
3:
    jmp lfi_fault_end_run_cb
1:

#ifdef ENABLE_SEGUE
    seg_gs_set %r11, %r10
#endif

    // Move current sandbox stack pointer to %r10
    movq REGS_RSP(%r11), %r10
    // Restore old sandbox stack pointer in the Regs struct.
    popq REGS_RSP(%r11)
    // Restore %r12.
    popq %r12
    // Restore the saved host stack pointer.
    movq %rsp, REGS_HOST_SP(%r11)
    // Restore sandbox stack pointer.
    movq %r10, %rsp

    fpctrl_resume %r11

#ifdef HAVE_PKU
    movq REGS_PKEY(%r11), %rcx
    movq %rax, %r11
    // Preserve rdx across the PKRU switch.
    movq %rdx, %r10
    pku_box_access %rcx
    movq %r11, %rax
    movq %r10, %rdx
#endif

#ifndef STORES_ONLY
    zero_caller_regs
#endif

    // Return to sandbox

    // This pop faults if the sandbox called back with its stack pointer at an
    // unmapped address, which the fault handler recovers from on behalf of the
    // sandbox.
.global lfi_fault_site_cb\with_struct
lfi_fault_site_cb\with_struct:
    popq %r11
    andl $0xffffffe0, %r11d
    addq %REG_BASE, %r11
    jmpq *%r11
.endm

.p2align 4
.global lfi_callback
lfi_callback:
    lfi_callback_gen 0

.p2align 4
.global lfi_callback_struct
lfi_callback_struct:
    lfi_callback_gen 1

#ifndef __APPLE__
.section .note.GNU-stack,"",@progbits
#endif
