#include "arch_asm.h"

.macro zero_regs
    xorq %rax, %rax
    xorq %rbx, %rbx
    xorq %rbp, %rbp
    xorq %r10, %r10
    // skip %r11 (target)
    xorq %r12, %r12
    xorq %r13, %r13
    // skip %r14 (base)
    xorps %xmm8, %xmm8
    xorps %xmm9, %xmm9
    xorps %xmm10, %xmm10
    xorps %xmm11, %xmm11
    xorps %xmm12, %xmm12
    xorps %xmm13, %xmm13
    xorps %xmm14, %xmm14
    xorps %xmm15, %xmm15
.endm

// We need to access the invoke info through a TLS variable. The most efficient
// TLS access works when the TLS model is initial-exec, but this is only usable
// when this code is in a library that is loaded at execution-time, making it
// unsuitable for libraries that are opened with dlopen.
//
// The most efficient sequence that works with dlopen uses x86-64 support for
// TLS descriptors, which can be enabled by compiling with -mtls-dialect=gnu2.
// In this model, the TLS lookup involves a function call that has a special
// calling convention, allowing us to avoid saving/restoring registers other
// than %rax. However, TLS descriptors may not always be available (e.g., when
// Bionic is the libc).
//
// The fallback is the standard x86-64 TLS global-dynamic access, which
// involves a normal function call to __tls_get_addr, requiring a full
// save/restore of all argument registers being used by the invocation.
//
// Both call-based sequences below are entered with %rsp 16-byte aligned and
// reserve a multiple of 16 bytes, so the call itself is made with the
// alignment the SysV ABI requires.
.macro get_invoke_info reg
#if defined(ENABLE_TLS_EXEC)
    movq %fs:0x0, \reg
    addq lfi_invoke_info@gottpoff(%rip), \reg
#elif defined(ENABLE_TLS_DESC)
    subq $16, %rsp
    movq %rax, (%rsp)
    leaq lfi_invoke_info@TLSDESC(%rip), %rax
    callq *lfi_invoke_info@TLSCALL(%rax)
    addq %fs:0x0, %rax
    movq %rax, \reg
    movq (%rsp), %rax
    addq $16, %rsp
#else
    // Save/restore registers used for arguments.
    pushq %rdi
    pushq %rsi
    pushq %rdx
    pushq %rcx
    pushq %r8
    pushq %r9
    // 128 bytes for %xmm0-%xmm7, plus 16 so that the six pushes above and this
    // reservation together come to a multiple of 16.
    subq $144, %rsp
    movdqu %xmm0, 0(%rsp)
    movdqu %xmm1, 16(%rsp)
    movdqu %xmm2, 32(%rsp)
    movdqu %xmm3, 48(%rsp)
    movdqu %xmm4, 64(%rsp)
    movdqu %xmm5, 80(%rsp)
    movdqu %xmm6, 96(%rsp)
    movdqu %xmm7, 112(%rsp)

    .byte 0x66
    leaq lfi_invoke_info@TLSGD(%rip), %rdi
    .byte 0x66, 0x66
    rex64 callq __tls_get_addr@PLT
    movq %rax, \reg

    movdqu 0(%rsp), %xmm0
    movdqu 16(%rsp), %xmm1
    movdqu 32(%rsp), %xmm2
    movdqu 48(%rsp), %xmm3
    movdqu 64(%rsp), %xmm4
    movdqu 80(%rsp), %xmm5
    movdqu 96(%rsp), %xmm6
    movdqu 112(%rsp), %xmm7
    addq $144, %rsp
    popq %r9
    popq %r8
    popq %rcx
    popq %rdx
    popq %rsi
    popq %rdi
#endif
.endm

.macro lazy_ctx_clone
    // Check if the context pointer is zero.
    cmpq $0, (%r11)
    jne 1f
    // Initialize the context pointer with the clone callback.
    call .trampoline_clone
1:
    // Load the context pointer from struct LFIContext **ctx.
    movq (%r11), %r11
.endm

.p2align 4
.global lfi_trampoline_struct
lfi_trampoline_struct:
    endbr64
    // save callee-saved registers
    pushq %r15
    // dummy push to keep the stack aligned
    pushq $0
    pushq %r14
    pushq %r13
    pushq %r12
    pushq %rbx
    pushq %rbp

    get_invoke_info %r13
    movq INVOKE_TARGETFN(%r13), %r12
    // Loads a pointer to the context pointer.
    movq INVOKE_BOX(%r13), %r14
#ifdef SEGUE_CACHE_GS
    leaq INVOKE_GS_BASE(%r13), %rbx
#endif
    movq INVOKE_CTX(%r13), %r13
    movq %r13, %r11

    lazy_ctx_clone

    movq REGS_RDI(%r11), %rdi
    movq REGS_RSI(%r11), %rsi
    movq REGS_RDX(%r11), %rdx
    movq REGS_RCX(%r11), %rcx
    movq REGS_R8(%r11), %r8
    movq REGS_R9(%r11), %r9
    movdqu REGS_XMM(0)(%r11), %xmm0
    movdqu REGS_XMM(1)(%r11), %xmm1
    movdqu REGS_XMM(2)(%r11), %xmm2
    movdqu REGS_XMM(3)(%r11), %xmm3
    movdqu REGS_XMM(4)(%r11), %xmm4
    movdqu REGS_XMM(5)(%r11), %xmm5
    movdqu REGS_XMM(6)(%r11), %xmm6
    movdqu REGS_XMM(7)(%r11), %xmm7

    jmp .lfi_trampoline_common

.global lfi_trampoline
.p2align 4
lfi_trampoline:
    endbr64
    // save callee-saved registers
    pushq %r15
    pushq $0
    pushq %r14
    pushq %r13
    pushq %r12
    pushq %rbx
    pushq %rbp

    get_invoke_info %r13
    movq INVOKE_TARGETFN(%r13), %r12
    // Loads a pointer to the context pointer.
    movq INVOKE_BOX(%r13), %r14
#ifdef SEGUE_CACHE_GS
    leaq INVOKE_GS_BASE(%r13), %rbx
#endif
    movq INVOKE_CTX(%r13), %r13
    movq %r13, %r11

    lazy_ctx_clone

    jmp .lfi_trampoline_common

// Direct trampoline that doesn't involve a thread-local lookup. Instead the
// info usually passed via the lfi_invoke_info thread-local are passed via
// the stack:
// (%rsp+24): n_stack (unused)
// (%rsp+16): lfiptr target
// (%rsp+8): struct LFIContext *box
// (%rsp): struct LFIContext **ctxp
.global lfi_trampoline_direct
.p2align 4
lfi_trampoline_direct:
    // ctxp
    popq %r11
    // box
    popq %r10

    // save callee-saved registers
    xchgq %r15, (%rsp)
    // xchgq %r14, -8(%rsp) not included yet
    pushq $0
    pushq %r14
    pushq %r13
    pushq %r12
    pushq %rbx
    pushq %rbp

    // Put arguments where we expect them.
    movq %r15, %r12 // target
    movq %r11, %r13 // ctxp
    movq %r14, %r15 // n_stack
    movq %r10, %r14 // box

    lazy_ctx_clone

#ifdef SEGUE_CACHE_GS
    get_invoke_info %rbx
    leaq INVOKE_GS_BASE(%rbx), %rbx
#endif

.lfi_trampoline_common:
    // A faulted box is never entered again: return as if the invocation
    // faulted.
    cmpb $0, BOX_FAULTED(%r14)
    jne .Ltrampoline_faulted

    // push sandbox rsp
    pushq REGS_RSP(%r11)

    // save current host stack
    movq %rsp, REGS_HOST_SP(%r11)
    // load sandbox rsp
    movq REGS_RSP(%r11), %rsp
    // load sandbox base
    movq REGS_BASE(%r11), %REG_BASE
#ifdef ENABLE_SEGUE
#ifdef SEGUE_CACHE_GS
    movq %rbx, CTX_GS_CACHE(%r11)
#endif
    seg_gs_set %r11, %rbx
#endif

    // load address of the lfi_retfn function that will make the return rtcall
    movq REGS_RETADDR(%r11), %r11
    // align stack
    andq $0xfffffffffffffff0, %rsp

    movq (%r13), %r13
    // load ctxreg pointer for the sandbox
    movq REGS_R15(%r13), %r15

    fpctrl_enter %r13

#ifdef HAVE_PKU
    movq %rcx, %rbx
    movq %rdx, %rbp
    pku_box_access REGS_PKEY(%r13)
    movq %rbp, %rdx
    movq %rbx, %rcx
#endif

    // Push the return address onto the sandbox stack. This faults if the
    // sandbox left its stack pointer at an unmapped address, which the fault
    // handler recovers from on behalf of the sandbox.
.global lfi_fault_site_tramp
lfi_fault_site_tramp:
    pushq %r11

    // load address of the target function
    movq %r12, %r11
    // apply mask just to be safe
    andl $0xffffffe0, %r11d
    addq %REG_BASE, %r11

#ifndef STORES_ONLY
    // Zero non-argument registers for full LFI.
    zero_regs
#endif

    // this function should return via a runtime call
    jmpq *%r11
    int3

.Ltrampoline_faulted:
    // Build the frame that lfi_ret_abort unwinds, without entering.
    pushq REGS_RSP(%r11)
    movq %rsp, REGS_HOST_SP(%r11)
    movq %r11, %rdi
    jmp lfi_fault_ret_host

// Accelerated return for library sandboxes.
.p2align 4
.global lfi_ret
lfi_ret:
#ifdef HAVE_PKU
    // Preserve both integer return registers across the PKRU switch.
    movq %rax, %rdi
    movq %rdx, %rsi
    pku_all_access
    movq %rdi, %rax
    movq %rsi, %rdx
#endif
    get_ctx %rdi
    fpctrl_exit %rdi
.global lfi_ret_end
lfi_ret_end:
    // The invocation did not end in an aborted callback.
    movq $0, CTX_ABORT_STATUS(%rdi)
// Return from the invocation after an aborted callback, keeping the abort
// status, otherwise the same as lfi_ret_end.
.global lfi_ret_abort
lfi_ret_abort:
    // restore host sp
    movq REGS_HOST_SP(%rdi), %rsp
    // save return registers
    movq %rax, REGS_RAX(%rdi)
    movq %rdx, REGS_RDX(%rdi)
    movdqu %xmm0, REGS_XMM(0)(%rdi)
    movdqu %xmm1, REGS_XMM(1)(%rdi)
    // restore sandbox sp to its initial value
    popq %rbp
    movq %rbp, REGS_RSP(%rdi)
    // return value should already be in %rax
    cld
    popq %rbp
    popq %rbx
    popq %r12
    popq %r13
    popq %r14
    // discard the dummy value
    addq $8, %rsp
    popq %r15
    ret

// lfi_fault_ret(struct LFIContext *ctx)
//
// The fault handler resumes a faulted context here, with the sandbox's PKU and
// FP state still loaded. Ends the innermost invocation on ctx as faulted.
.p2align 4
.global lfi_fault_ret
lfi_fault_ret:
    endbr64
#ifdef HAVE_PKU
    pku_all_access
#endif
    // Discard pending x87 exceptions and register contents, which the next
    // waiting x87 instruction would otherwise raise or hand to the host.
    fnclex
    emms
    fpctrl_exit %rdi
    jmp .Lfault_ret_common

// lfi_fault_ret_host(struct LFIContext *ctx)
//
// Same as lfi_fault_ret, for callers already running with the host's state
// (runtime call handlers, and the trampoline above).
.p2align 4
.global lfi_fault_ret_host
lfi_fault_ret_host:
    endbr64
.Lfault_ret_common:
    movq $ABORT_KIND_FAULT, CTX_ABORT_STATUS(%rdi)
    // The invocation returns zero.
    xorl %eax, %eax
    xorl %edx, %edx
    xorps %xmm0, %xmm0
    xorps %xmm1, %xmm1
    jmp lfi_ret_abort

// TODO: we can make this more efficient with one rsp subtraction.
.macro pushx xmm
    subq $16, %rsp
    movdqu \xmm, (%rsp)
.endm

.macro popx xmm
    movdqu (%rsp), \xmm
    addq $16, %rsp
.endm

// Slowpath taken when the sandbox context needs to be initialized.
//
// Reached by a call made with %rsp 16-byte aligned.
.p2align 4
.trampoline_clone:
    subq $8, %rsp
    pushq %rdi
    pushq %rsi
    pushq %rdx
    pushq %rcx
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushx %xmm0
    pushx %xmm1
    pushx %xmm2
    pushx %xmm3
    pushx %xmm4
    pushx %xmm5
    pushx %xmm6
    pushx %xmm7
    movq %r14, %rdi
    movq %r11, %rsi
    callq lfi_clone
    popx %xmm7
    popx %xmm6
    popx %xmm5
    popx %xmm4
    popx %xmm3
    popx %xmm2
    popx %xmm1
    popx %xmm0
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rcx
    popq %rdx
    popq %rsi
    popq %rdi
    addq $8, %rsp
    ret

#ifndef __APPLE__
.section .note.GNU-stack,"",@progbits
#endif
