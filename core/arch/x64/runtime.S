#include "arch_asm.h"

.text

// lfi_ctx_entry(struct LFIContext *ctx, uintptr_t *host_sp_ptr, uintptr_t entry)
.global lfi_ctx_entry
.p2align 4
lfi_ctx_entry:
    // save callee-saved registers to stack
    pushq %r15
    pushq %r14
    pushq %r13
    pushq %r12
    pushq %rbx
    pushq %rbp
    // save stack to host_sp_ptr
    movq %rsp, (%rsi)
    movq %rsp, CTX_RUN_HOST_SP(%rdi)
    // put entrypoint in %r11
    movq %rdx, %r11

    // load all registers
    movq REGS_RSP(%rdi), %rsp
    movq REGS_RAX(%rdi), %rax
    movq REGS_RCX(%rdi), %rcx
    movq REGS_RDX(%rdi), %rdx
    movq REGS_RBX(%rdi), %rbx
    movq REGS_RBP(%rdi), %rbp
    movq REGS_RSI(%rdi), %rsi
    movq REGS_R8(%rdi), %r8
    movq REGS_R9(%rdi), %r9
    movq REGS_R10(%rdi), %r10
    // %r11 skipped because it holds the entrypoint
    movq REGS_R12(%rdi), %r12
    movq REGS_R13(%rdi), %r13
    movq REGS_R14(%rdi), %r14
#ifdef ENABLE_SEGUE
    seg_gs_set %rdi, %r15
#endif
    movq REGS_R15(%rdi), %r15
    fpctrl_enter %rdi

#ifdef HAVE_PKU
    // enabling PKU clobbers %rcx, %rdx, %rax
    movq REGS_PKEY(%rdi), %rcx
    movq REGS_RDI(%rdi), %rdi
    pku_box_access %rcx
    xorl %eax, %eax
#else
    movq REGS_RDI(%rdi), %rdi
#endif

    // zero vector registers
    xorps %xmm0, %xmm0
    xorps %xmm1, %xmm1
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

    jmpq *%r11

// lfi_ctx_end(struct LFIContext *ctx, int val)
.global lfi_ctx_end
.p2align 4
lfi_ctx_end:
    // restore host_sp
    movq REGS_HOST_SP(%rdi), %rsp
    // put val in the return register
    movq %rsi, %rax
    cld
    // restore callee-saved registers saved in lfi_ctx_entry
    popq %rbp
    popq %rbx
    popq %r12
    popq %r13
    popq %r14
    popq %r15
    ret

// lfi_fault_end_run(struct LFIContext *ctx, int val)
//
// The fault handler resumes a faulted context that was entered with
// lfi_ctx_run here, with the sandbox's PKU and FP control state still loaded.
// Ends the run with val.
.global lfi_fault_end_run
.p2align 4
lfi_fault_end_run:
    endbr64
#ifdef HAVE_PKU
    pku_all_access
#endif
    // Discard pending x87 exceptions and register contents, which the next
    // waiting x87 instruction would otherwise raise or hand to the host.
    fnclex
    emms
    fpctrl_exit %rdi
    jmp lfi_ctx_end

.global lfi_syscall_entry
.p2align 4
lfi_syscall_entry:
#ifdef HAVE_PKU
    movq %rax, CTXREG_SCRATCH0_OFFSET(%r15)
    movq %rdx, CTXREG_SCRATCH1_OFFSET(%r15)
    pku_all_access
    movq CTXREG_SCRATCH0_OFFSET(%r15), %rax
    movq CTXREG_SCRATCH1_OFFSET(%r15), %rdx
#endif
    get_ctx %rcx
    // save registers
    movq %rsp, REGS_RSP(%rcx)
    movq %rax, REGS_RAX(%rcx)
    // rcx clobbered
    movq %rdx, REGS_RDX(%rcx)
    movq %rbx, REGS_RBX(%rcx)
    movq %rbp, REGS_RBP(%rcx)
    movq %rsi, REGS_RSI(%rcx)
    movq %rdi, REGS_RDI(%rcx)
    movq %r8,  REGS_R8(%rcx)
    movq %r9,  REGS_R9(%rcx)
    movq %r10, REGS_R10(%rcx)
    movq %r11, REGS_R11(%rcx)
    fpctrl_exit %rcx
    movdqu %xmm0, REGS_XMM(0)(%rcx)
    movdqu %xmm1, REGS_XMM(1)(%rcx)
    movdqu %xmm2, REGS_XMM(2)(%rcx)
    movdqu %xmm3, REGS_XMM(3)(%rcx)
    movdqu %xmm4, REGS_XMM(4)(%rcx)
    movdqu %xmm5, REGS_XMM(5)(%rcx)
    movdqu %xmm6, REGS_XMM(6)(%rcx)
    movdqu %xmm7, REGS_XMM(7)(%rcx)
    movdqu %xmm8, REGS_XMM(8)(%rcx)
    movdqu %xmm9, REGS_XMM(9)(%rcx)
    movdqu %xmm10, REGS_XMM(10)(%rcx)
    movdqu %xmm11, REGS_XMM(11)(%rcx)
    movdqu %xmm12, REGS_XMM(12)(%rcx)
    movdqu %xmm13, REGS_XMM(13)(%rcx)
    movdqu %xmm14, REGS_XMM(14)(%rcx)
    movdqu %xmm15, REGS_XMM(15)(%rcx)

    // restore host stack and call handler
    movq REGS_HOST_SP(%rcx), %rsp
    cld
    fpctrl_push_host %rcx
    pushq %rcx
    movq %rcx, %rdi
    callq lfi_syscall_handler
    popq %rcx
    fpctrl_pop_host %rcx

#ifdef ENABLE_SEGUE
    seg_gs_set %rcx, %rax
#endif

    // restore registers
    movq REGS_RSP(%rcx), %rsp
    movq REGS_RAX(%rcx), %rax
    movq REGS_RDI(%rcx), %rdi
    movq REGS_RDX(%rcx), %rdx
    movq REGS_RBX(%rcx), %rbx
    movq REGS_RBP(%rcx), %rbp
    movq REGS_RSI(%rcx), %rsi
    movq REGS_R8(%rcx), %r8
    movq REGS_R9(%rcx), %r9
    movq REGS_R10(%rcx), %r10
    movq REGS_R11(%rcx), %r11
    movdqu REGS_XMM(0)(%rcx), %xmm0
    movdqu REGS_XMM(1)(%rcx), %xmm1
    movdqu REGS_XMM(2)(%rcx), %xmm2
    movdqu REGS_XMM(3)(%rcx), %xmm3
    movdqu REGS_XMM(4)(%rcx), %xmm4
    movdqu REGS_XMM(5)(%rcx), %xmm5
    movdqu REGS_XMM(6)(%rcx), %xmm6
    movdqu REGS_XMM(7)(%rcx), %xmm7
    movdqu REGS_XMM(8)(%rcx), %xmm8
    movdqu REGS_XMM(9)(%rcx), %xmm9
    movdqu REGS_XMM(10)(%rcx), %xmm10
    movdqu REGS_XMM(11)(%rcx), %xmm11
    movdqu REGS_XMM(12)(%rcx), %xmm12
    movdqu REGS_XMM(13)(%rcx), %xmm13
    movdqu REGS_XMM(14)(%rcx), %xmm14
    movdqu REGS_XMM(15)(%rcx), %xmm15
    fpctrl_resume %rcx
#ifdef HAVE_PKU
    movq %rax, CTXREG_SCRATCH0_OFFSET(%r15)
    movq %rdx, CTXREG_SCRATCH1_OFFSET(%r15)
    pku_box_access REGS_PKEY(%rcx)
    movq CTXREG_SCRATCH0_OFFSET(%r15), %rax
    movq CTXREG_SCRATCH1_OFFSET(%r15), %rdx
#endif
    movq $0, %rcx // clobbered
    jmpq *%r11

// Unsupported runtime call.
.global lfi_rtcall_bad
.p2align 4
lfi_rtcall_bad:
    endbr64
// The fault handler recovers from this trap on behalf of the sandbox.
.global lfi_fault_site_rtcall
lfi_fault_site_rtcall:
    ud2

#ifndef __APPLE__
.section .note.GNU-stack,"",@progbits
#endif
