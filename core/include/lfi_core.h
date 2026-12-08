#pragma once

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

// A pointer inside an LFI sandbox. By default, an lfiptr is also a valid host
// pointer, but in some future configurations this may not necessarily hold.
typedef uintptr_t lfiptr;

// The LFIEngine tracks a large pool of virtual memory and manages the
// allocation of sandboxes from this pool.
struct LFIEngine;

// An LFIBox represents a region of the virtual address space reserved for a
// sandbox. There is one LFIBox object per sandbox.
struct LFIBox;

// An LFIContext represents a sandbox execution context, tracking the
// sandbox's registers, thread pointer, stack, and a reference to the
// corresponding LFIBox. There may be multiple LFIContexts for one LFIBox,
// corresponding to multiple sandbox threads.
struct LFIContext;

struct LFIOptions {
    // System page size.
    size_t pagesize;

    // Sandbox size.
    size_t boxsize;

    // Display verbose debugging information using the system logger.
    bool verbose;

    // Enable stores-only mode (for verification).
    bool stores_only;

    // Disable verification (unsafe).
    bool no_verify;

    // Allow WX mappings (unsafe).
    //
    // If allow_wx is enabled you must also enable no_verify.
    bool allow_wx;

    // Disable address space layout randomization within the sandbox.
    //
    // By default, mappings that are created without a fixed address are placed
    // at a random page-aligned location within the sandbox region. Setting
    // no_aslr makes placement deterministic.
    bool no_aslr;

    // Do not initialize a sigaltstack automatically. For multithreaded
    // sandboxes, if a signal arrives during sandbox execution, the signal
    // handler must execute on a different stack from the sandbox stack,
    // because otherwise other sandbox threads could manipulate the stack that
    // the host signal handler executes on. The user is responsible for making
    // sure that signal handlers use SA_ONSTACK. If this option is enabled,
    // the user is also responsible for creating an alternate signal stack.
    //
    // The stack is per-thread: every thread that enters a sandbox gets one on
    // entry and it is freed when that thread exits. A thread that already has
    // an alternate stack does not get a new one.
    bool no_init_sigaltstack;

    // Make runtime calls only through the context register.
    bool ctxreg_rtcalls;
};

struct LFIBoxInfo {
    // Base address of the sandbox in the host address space.
    uintptr_t base;

    // Total size of the sandbox.
    size_t size;

    // Minimum accessible address.
    lfiptr min;

    // One past the maximum accessible address.
    lfiptr max;

    // One past the maximum address that may be marked as executable.
    lfiptr max_exec;
};

struct LFIMapInfo {
    int prot;
    int flags;
    int fd;
    off_t offset;
};

#define LFI_PROT_NONE  0
#define LFI_PROT_READ  1
#define LFI_PROT_WRITE 2
#define LFI_PROT_EXEC  4
#define LFI_PROT_BTI   16

// CAUTION: the runtime must be careful allowing mappings with MAP_SHARED,
// since such a page could be mapped twice: once as W and once as X. Thus, the
// user of liblfi should not allow the sandbox to aliased WX mappings via
// MAP_SHARED, and liblfi does not internally enforce this restriction.
#define LFI_MAP_SHARED    1
#define LFI_MAP_PRIVATE   2
#define LFI_MAP_FIXED     16
#define LFI_MAP_ANONYMOUS 32

// We use MAP_EXECUTABLE to indicate that the memory mapping should be
// allocated from the region of the sandbox where code pages may be allocated.
// For certain architectures/configurations of LFI pages may only be marked as
// executable if they are in a certain region of the sandbox (e.g., not in the
// top 128MiB of the sandbox).
#define LFI_MAP_EXECUTABLE 0x1000

// LFI_MAP_RESERVE marks a mapping (normally PROT_NONE) that only reserves
// address space, such as the region a heap may later grow into. It is
// occupied for placement purposes, but lfi_box_mprotect_mapped treats it as
// unmapped. It has no effect on the host mapping.
#define LFI_MAP_RESERVE 0x2000

// LFI_MAP_PINNED marks a mapping the runtime owns, such as the callback
// trampolines or a thread stack that the runtime frees itself. The calls that
// act on behalf of the sandbox (lfi_box_mapat_noreplace, lfi_box_mapat_unpinned,
// lfi_box_munmap_unpinned, and lfi_box_mprotect_mapped) refuse any range that
// overlaps a pinned mapping, so sandbox code cannot replace, unmap, or change
// the protection of it. It has no effect on the host mapping.
#define LFI_MAP_PINNED 0x4000

// Creates a new LFI engine and reserves virtual address space for 'n'
// sandboxes up front. Further sandboxes can still be created: each reserves its
// own address space when it is created, and gives it back when it is freed.
struct LFIEngine *
lfi_new(struct LFIOptions opts, size_t nsandboxes);

// Frees the LFIEngine.
void
lfi_free(struct LFIEngine *lfi);

// Sets the system call handler for the given engine.
void
lfi_sys_handler(struct LFIEngine *engine,
    void (*sys_handler)(struct LFIContext *ctx));

// Returns the options for this LFIEngine.
struct LFIOptions
lfi_opts(struct LFIEngine *lfi);

// Creates a new LFIBox by allocating a portion of the virtual address space.
struct LFIBox *
lfi_box_new(struct LFIEngine *lfi);

// Return the engine that this box belongs to.
struct LFIEngine *
lfi_box_engine(struct LFIBox *box);

// Set this box's associated user data.
void
lfi_box_setdata(struct LFIBox *box, void *userdata);

// Return this box's associated user data.
void *
lfi_box_data(struct LFIBox *box);

// Returns information about the sandbox (base and size).
struct LFIBoxInfo
lfi_box_info(struct LFIBox *box);

// Each of these is internally synchronized on a per-box lock, so concurrent
// calls on the same box from different threads are safe.
//
// lfi_box_free is teardown and is not safe to call concurrently with anything
// else on the same box. The pure accessors (l2p, p2l, info, ptrvalid,
// bufvalid) take no lock since they only read immutable box bounds.

// Creates a new memory mapping in the sandbox at 'addr'. Returns -1 on
// failure. May run the verifier for executable pages. Disallows shared
// mappings to prevent double mapping pages as W and X.
lfiptr
lfi_box_mapat(struct LFIBox *box, lfiptr addr, size_t size, int prot, int flags,
    int fd, off_t off);

// Same as lfi_box_mapat, but atomically fails (returning -1) if any page in
// the range is already mapped, other than by an LFI_MAP_RESERVE reservation,
// which is replaced.
lfiptr
lfi_box_mapat_noreplace(struct LFIBox *box, lfiptr addr, size_t size, int prot,
    int flags, int fd, off_t off);

// Same as lfi_box_mapat, but atomically fails (returning -1) if any page in
// the range is part of an LFI_MAP_PINNED mapping.
lfiptr
lfi_box_mapat_unpinned(struct LFIBox *box, lfiptr addr, size_t size, int prot,
    int flags, int fd, off_t off);

// Registers an existing memory mapping in the sandbox at 'addr'. This is used
// in cases where the system loader has already mmapped a region in the sandbox
// before liblfi has started. Returns -1 on failure. May run the verifier for
// executable pages.
lfiptr
lfi_box_mapat_register(struct LFIBox *box, lfiptr addr, size_t size, int prot,
    int flags, int fd, off_t off);

// Creates a new memory mapping in the sandbox at an arbitrary location,
// similar to mapat.
lfiptr
lfi_box_mapany(struct LFIBox *box, size_t size, int prot, int flags, int fd,
    off_t off);

// Creates a new memory mapping in the sandbox at an arbitrary location,
// similar to mapat, but does not perform verification (use with caution).
lfiptr
lfi_box_mapany_noverify(struct LFIBox *box, size_t size, int prot, int flags,
    int fd, off_t off);

// Unmaps a memory mapping in the sandbox. Returns -1 on failure.
int
lfi_box_munmap(struct LFIBox *box, lfiptr addr, size_t size);

// Same as lfi_box_munmap, but atomically fails if any page in the range is part
// of an LFI_MAP_PINNED mapping. Returns 0 on success or -EINVAL on failure.
int
lfi_box_munmap_unpinned(struct LFIBox *box, lfiptr addr, size_t size);

// Changes the protection of a memory mapping inside the sandbox. May run the
// verifier for executable pages.
int
lfi_box_mprotect(struct LFIBox *box, lfiptr addr, size_t size, int prot);

// Same as lfi_box_mprotect but does not perform verification (use with
// caution).
int
lfi_box_mprotect_noverify(struct LFIBox *box, lfiptr addr, size_t size,
    int prot);

// Same as lfi_box_mprotect, but atomically checks that every page in the range
// is mapped (and not an LFI_MAP_RESERVE reservation) first. 'addr' and 'size'
// must be page aligned and 'size' non-zero. Returns 0 on success, -ENOMEM if
// any page in the range is not mapped, -EACCES if any page is part of an
// LFI_MAP_PINNED mapping, or -EINVAL on any other failure.
int
lfi_box_mprotect_mapped(struct LFIBox *box, lfiptr addr, size_t size, int prot);

// Queries memory mapping information for a page. Returns true if the page is
// mapped and places the info in 'info', or false if the page is not mapped.
bool
lfi_box_mquery(struct LFIBox *box, lfiptr addr, struct LFIMapInfo *info);

// Returns whether a pointer is valid within the given sandbox.
bool
lfi_box_ptrvalid(struct LFIBox *box, lfiptr addr);

// Returns whether a buffer is valid within the given sandbox.
bool
lfi_box_bufvalid(struct LFIBox *box, lfiptr addr, size_t size);

// Returns the length (not including the terminator) of the null-terminated
// string at `addr`, scanning at most `max` characters. The scan is also
// bounded by the end of the sandbox, so it cannot read past the box even
// if `max` is larger than the remaining sandbox space. Returns SIZE_MAX
// if `addr` is not a valid sandbox pointer or if no null terminator is
// found within the scan limit.
size_t
lfi_box_strnlen(struct LFIBox *box, lfiptr addr, size_t max);

// Copies data out from the given sandbox location.
void *
lfi_box_copyfm(struct LFIBox *box, void *dst, lfiptr src, size_t size);

// Copies data in to the given sandbox location.
lfiptr
lfi_box_copyto(struct LFIBox *box, lfiptr dst, const void *src, size_t size);

// Same as lfi_box_copyto, but copies nothing and returns false unless every
// page of the destination is mapped writable (and not an LFI_MAP_RESERVE
// reservation). Use this to write to sandbox memory whose address the sandbox
// chose, since the plain copy would fault in the host. The check and the copy
// happen under the box lock, so a concurrent munmap or mprotect cannot slip in
// between.
bool
lfi_box_copyto_checked(struct LFIBox *box, lfiptr dst, const void *src,
    size_t size);

// Use of the following two functions assumes that the sandbox and host share
// an address space.
//
// Converts a sandbox pointer to a host pointer. Assumes l is valid.
uintptr_t
lfi_box_l2p(struct LFIBox *box, lfiptr l);

// Converts a host pointer to a sandbox pointer.
uintptr_t
lfi_box_p2l(struct LFIBox *box, uintptr_t p);

// Deprecated.
bool
lfi_box_cbinit(struct LFIBox *box);

// Register fn as a callback. Returns the function pointer that should be
// passed to the sandbox code in order to call 'fn'. Returns NULL if there are
// no more callback slots available or if callback initialization failed.
void *
lfi_box_register_cb(struct LFIBox *box, void *fn);

// Similar to lfi_box_register_cb, but expects the arguments and return values
// to be accessed through the struct LFIContext associated with the callback
// invoker.
void *
lfi_box_register_cb_struct(struct LFIBox *box, void *fn);

// Unregister fn as a callback.
void
lfi_box_unregister_cb(struct LFIBox *box, void *fn);

// Mark the current callback as 'aborted' meaning it will directly return
// instead of going back to the sandbox.
void
lfi_ctx_abort_cb(struct LFIContext *ctx);

// Returns true if the most recent invocation on ctx to return was ended by an
// aborted callback.
bool
lfi_ctx_abort_cb_status(struct LFIContext *ctx);

// Fault recovery.
//
// By default, a sandbox that faults takes down the whole process, just as a
// fault in the host would. With recovery enabled for a box, the runtime
// instead catches the signal, marks the box as faulted, and returns from the
// invocation that faulted as if the sandboxed function had returned zero. The
// box then stays faulted: further invocations return immediately (with zeroed
// return values) without entering the sandbox, so the caller should treat the
// sandbox as unavailable and eventually free it.
//
// Recovery requires that the fault is delivered on an alternate signal stack,
// since the sandbox stack may be the reason for the fault and must not hold
// the host's signal frame (see no_init_sigaltstack). A fault delivered on the
// sandbox stack is not recovered. Threads that enter a sandbox through
// lfi_ctx_run or lfi_clone, and the thread that enables recovery, get one
// automatically. Other threads that run in the box at the
// time of the fault keep running until they leave it, since a faulted box does
// not stop them.

// Why a box was marked as faulted.
enum {
    LFI_FAULT_NONE = 0,
    // Sandbox code raised a hardware exception (delivered as a signal).
    LFI_FAULT_SIGNAL = 1,
    // The sandbox asked to exit, either as a whole or from a context that the
    // host invoked (reported by the Linux runtime through lfi_ctx_fault).
    LFI_FAULT_EXIT = 2,
    // The sandbox made a runtime call that the runtime could not service
    // (reported through lfi_ctx_fault).
    LFI_FAULT_RUNTIME = 3,
};

struct LFIFaultInfo {
    // One of the LFI_FAULT_* values.
    int kind;
    // For LFI_FAULT_SIGNAL, the signal number and its si_code. For
    // LFI_FAULT_EXIT, code is the exit status the sandbox requested.
    int signo;
    int code;
    // For LFI_FAULT_SIGNAL, the address of the faulting instruction, which is
    // inside the sandbox unless a runtime transition faulted on behalf of the
    // sandbox, and the faulting memory address (si_addr).
    uintptr_t pc;
    uintptr_t addr;
};

// Enables fault recovery for box. This does not install any signal handlers:
// faults are only recovered if the signals they raise reach lfi_handle_signal,
// either from the host's own handlers or from the ones that
// lfi_install_fault_handlers installs. Returns false (and sets lfi_errno) if
// recovery is not supported on this platform or memory could not be
// allocated.
bool
lfi_box_enable_recovery(struct LFIBox *box);

// Installs process-wide handlers for SIGSEGV, SIGBUS, SIGILL, SIGFPE and
// SIGTRAP that call lfi_handle_signal, and pass every signal it does not
// handle to the handler that was installed before them, so they can coexist
// with host crash handlers. Handlers that the host installs later replace
// them, and must call lfi_handle_signal themselves. Calls after the first do
// nothing. Returns false (and sets lfi_errno) if recovery is not supported on
// this platform or the handlers could not be installed.
bool
lfi_install_fault_handlers(void);

// Returns true if recovery is enabled for box.
bool
lfi_box_recovery_enabled(struct LFIBox *box);

// Returns true if box has faulted. If info is non-NULL and the box has
// faulted, *info describes the first fault.
bool
lfi_box_faulted(struct LFIBox *box, struct LFIFaultInfo *info);

// Returns true if the most recent invocation or lfi_ctx_run on ctx to return
// was ended because the box faulted, rather than by the sandbox returning.
// A run that ends this way returns 128 plus the signal number for
// LFI_FAULT_SIGNAL, the exit status for LFI_FAULT_EXIT, or 128 plus SIGABRT
// for LFI_FAULT_RUNTIME. A fault in an invocation made from a callback also
// ends the invocation or run that made the callback.
bool
lfi_ctx_fault_status(struct LFIContext *ctx);

// Marks ctx's box as faulted and ends the innermost invocation (or
// lfi_ctx_run) on ctx as if it had faulted. Intended for runtime call
// handlers, such as a system call handler, that find that the sandbox cannot
// continue, and must not be called from a callback. Does not return if
// recovery is enabled for the box. Otherwise it returns without doing
// anything, and the caller should fall back to terminating.
void
lfi_ctx_fault(struct LFIContext *ctx, const struct LFIFaultInfo *info);

// For hosts that install their own signal handlers, instead of calling
// lfi_install_fault_handlers: call this first from the handler for each of
// SIGSEGV, SIGBUS, SIGILL, SIGFPE and SIGTRAP. Returns true if the signal was
// a fault in a box with recovery enabled, in which case ucontext has been
// modified so that returning from the handler recovers, and the handler must
// return without doing anything else. Returns false otherwise, and the
// handler should treat the signal as it would without LFI. Async-signal-safe.
//
// The handlers must be installed with SA_SIGINFO, and with SA_ONSTACK so that
// they run on the alternate signal stack (see no_init_sigaltstack), because
// the sandbox's stack may be what faulted. Recovery also assumes that the
// handler is not interrupted by another signal that enters the same sandbox,
// so blocking all signals in sa_mask is recommended.
bool
lfi_handle_signal(int sig, siginfo_t *info, void *ucontext);

// Frees all resources associated with box and deallocates its reservation in
// the LFIEngine in which it was allocated.
void
lfi_box_free(struct LFIBox *box);

// Creates a new LFIContext for a given sandbox, along with a user-provided
// data pointer.
struct LFIContext *
lfi_ctx_new(struct LFIBox *box, void *userdata);

// Returns the ctxp user data pointer for ctx.
void *
lfi_ctx_data(struct LFIContext *ctx);

// Begins executing the sandbox context.
int
lfi_ctx_run(struct LFIContext *ctx, uintptr_t entry);

// Frees the sandbox context.
void
lfi_ctx_free(struct LFIContext *ctx);

// Returns a pointer to the sandbox context's registers, which can be read and
// written.
struct LFIRegs *
lfi_ctx_regs(struct LFIContext *ctx);

// Returns the sandbox thread pointer.
uint64_t
lfi_ctx_get_tp(struct LFIContext *ctx);

// Sets the sandbox thread pointer.
void
lfi_ctx_set_tp(struct LFIContext *ctx, uint64_t tp);

// Initializes registers to values that maintain sandbox invariants
// (essentially, this sets all sandbox-reserved registers to the sandbox base
// address).
void
lfi_ctx_regs_init(struct LFIContext *ctx);

// Points the CTXREG register at this ctx's ctxreg array. Used after copying
// registers from another ctx (e.g., in clone) to undo the inherited CTXREG
// pointing at the source ctx.
void
lfi_ctx_regs_relink_ctxreg(struct LFIContext *ctx);

// Causes the sandbox context to exit with a given exit code, returning control
// to lfi_ctx_run with that code.
//
// Only valid while the context is executing under lfi_ctx_run. Calling this
// from inside an invocation (LFI_INVOKE) causes an abort.
void
lfi_ctx_exit(struct LFIContext *ctx, int code);

// Returns the sandbox associated with the given context.
struct LFIBox *
lfi_ctx_box(struct LFIContext *ctx);

// Initialize the sandbox's return function. This will create a function inside
// the sandbox that calls lfi_ret, and will be used as the return address for
// LFI_INVOKE calls into the sandbox. The new memory allocated in the sandbox
// will be marked as PROT_EXEC. Returns false if the return function could not
// be created.
bool
lfi_box_init_ret(struct LFIBox *box);

// Register the sandbox's return function as retaddr. This is similar to
// lfi_box_init_ret, but rather than dynamically creating the lfi_ret function
// inside the sandbox, this assumes that it already exists and simply registers
// it. This is useful if the platform has PROT_EXEC memory restrictions.
void
lfi_box_register_ret(struct LFIBox *box, lfiptr retaddr);

// Register a clone callback. This callback will be called when transferring
// control to a NULL LFI context through the LFI trampoline (e.g., via
// LFI_INVOKE). The callback should return a newly initialized LFI context that
// will be used for the invocation.
void
lfi_set_clone_cb(struct LFIEngine *engine,
    struct LFIContext *(*clone_cb)(struct LFIBox *) );

// Registers a cleanup callback for the calling thread. The callback runs when
// the thread exits, before the runtime releases the thread's own per-thread
// state (such as its alternate signal stack), so it is still allowed to enter
// the sandbox.
// Returns false if the callback could not be registered.
bool
lfi_set_thread_cleanup(void (*cleanup)(void *data), void *data);

// Returns the data most recently passed to lfi_set_thread_cleanup on this
// thread, or NULL if there is none.
void *
lfi_thread_cleanup_data(void);

// Return the currently active sandbox context.
struct LFIContext *
lfi_cur_ctx(void);

// Returns the error code for the current error.
int
lfi_errno(void);

// Returns a string description of the current error.
const char *
lfi_errmsg(void);

// Possible values returned by lfi_error().
enum {
    // No error.
    LFI_ERR_NONE = 0,
    // Allocation error (malloc failed).
    LFI_ERR_ALLOC = 1,
    // Error inside libboxmap (sandbox allocator).
    LFI_ERR_BOXMAP = 2,
    // Error reserving memory for a sandbox.
    LFI_ERR_RESERVE = 3,
    // Error inside libmmap (sandbox memory mapper).
    LFI_ERR_MMAP = 4,
    // Error creating sigaltstack.
    LFI_ERR_SIGALTSTACK = 5,
    // Error with protection keys.
    LFI_ERR_PKU = 6,
    // Option not supported in this configuration.
    LFI_ERR_UNSUPPORTED = 7,
    // Error installing a signal handler.
    LFI_ERR_SIGNAL = 8,
};

struct LFIInvokeInfo {
    struct LFIContext **ctx;
    lfiptr targetfn;
    struct LFIBox *box;
    uintptr_t gs_base;
};

#ifdef __cplusplus
#define lfi_thread_local __thread
#else
#define lfi_thread_local _Thread_local
#endif

extern lfi_thread_local struct LFIInvokeInfo lfi_invoke_info __asm__(
    "lfi_invoke_info");

// Sets the thread-local lfi_invoke_info. Provided as a function so that
// callers do not have to access the thread-local directly; in C++ this
// avoids a compiler-generated thread_local wrapper at the call site.
void
lfi_set_invoke_info(struct LFIContext **ctx, lfiptr targetfn,
    struct LFIBox *box);

// Direct trampoline that loads arguments/return values from the struct
// LFIContext that is used in the invocation.
void
lfi_trampoline_struct(void) __asm__("lfi_trampoline_struct");

void
lfi_clone(struct LFIBox *box, struct LFIContext **ctxp) __asm__("lfi_clone");

#define LFI_X(x, y)  x##y
#define LFI_XX(x, y) LFI_X(x, y)

#define LFI_INVOKE_NAMED(name, box_, ctxp, fn, ret_type, args, ...) \
    __extension__({                                                 \
        ret_type LFI_XX(__lfi_trampoline, name)                     \
            args __asm__("lfi_trampoline");                         \
        lfi_invoke_info.ctx = ctxp;                                 \
        lfi_invoke_info.targetfn = fn;                              \
        lfi_invoke_info.box = box_;                                 \
        LFI_XX(__lfi_trampoline, name)(__VA_ARGS__);                \
    })

// LFI_INVOKE(struct LFIContext **ctx, lfiptr fn, return type, arg types, ...)
#define LFI_INVOKE(box_, ctxp, fn, ret_type, args, ...) \
    LFI_INVOKE_NAMED(__COUNTER__, box_, ctxp, fn, ret_type, args, __VA_ARGS__)

#ifdef __cplusplus
}
#endif
