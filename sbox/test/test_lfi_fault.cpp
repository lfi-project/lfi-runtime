// Fault recovery: a sandbox created with recover_faults survives faults in
// the library, which then becomes unavailable without affecting the process
// or other sandboxes.

#include "sbox/lfi.h"

#include <atomic>
#include <csignal>
#include <cstdio>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

#include "test_helpers.h"

#define SKIP(why) printf("ok %d - %s # SKIP %s\n", tests_run, current_test_name, why)

using Sb = sbox::Sandbox<sbox::LFI>;
using Kind = sbox::FaultInfo::Kind;

static std::unique_ptr<Sb> make() {
    sbox::CreateOptions opts;
    opts.recover_faults = true;
    auto sb = Sb::create("./faultlib.lfi", opts);
    assert(sb);
    assert(!sb->faulted());
    assert(sb->fault_info().kind == Kind::None);
    assert(sb->call<int(int, int)>("add", 1, 2) == 3);
    return sb;
}

// Checks that the sandbox is faulted and that calls no longer run.
static void check_unavailable(Sb& sb) {
    assert(sb.faulted());
    assert(sb.call<int(int, int)>("add", 1, 2) == 0);
    assert(!sb.alloc<int>(4));
    sb.free(sbox::sbox<int*>(nullptr));
}

static Sb* nested_sb;

static int nested_crash_cb(int x) {
    int r = nested_sb->call<int(int)>("crash_null", x);
    assert(r == 0);
    assert(nested_sb->faulted());
    return x + 100;
}

int main() {
    if (!sbox::LFIManager::init(3)) {
        fprintf(stderr, "LFIManager::init(3) failed\n");
        return 77;
    }

    TEST("without recover_faults, a fault terminates the process");
    {
        fflush(stdout);
        pid_t pid = fork();
        assert(pid >= 0);
        if (pid == 0) {
            auto sb = Sb::create("./faultlib.lfi");
            sb->call<int(int)>("crash_null", 1);
            _exit(0);
        }
        int status;
        assert(waitpid(pid, &status, 0) == pid);
        // Normally SIGSEGV, but a sanitizer may report the fault and abort.
        assert(WIFSIGNALED(status) ||
               (WIFEXITED(status) && WEXITSTATUS(status) != 0));
    }
    PASS();

    // A sandbox that is not involved in any of the faults below.
    auto bystander = Sb::create("./testlib.lfi");
    assert(bystander);

    TEST("null dereference");
    {
        auto sb = make();
        assert(sb->call<int(int)>("crash_null", 5) == 0);
        auto f = sb->fault_info();
        assert(f.kind == Kind::Signal);
        assert(f.signo == SIGSEGV);
        assert(lfi_box_ptrvalid(sb->native_handle(), f.pc));
        check_unavailable(*sb);
        assert(bystander->call<int(int, int)>("add", 2, 3) == 5);
    }
    PASS();

    TEST("trap instruction");
    {
        auto sb = make();
        sb->call<void()>("crash_trap");
        auto f = sb->fault_info();
        assert(f.kind == Kind::Signal);
        assert(f.signo == SIGTRAP || f.signo == SIGILL);
        check_unavailable(*sb);
    }
    PASS();

    TEST("stack overflow");
    {
        auto sb = make();
        assert(sb->call<int(int)>("crash_stack_overflow", 0) == 0);
        assert(sb->fault_info().signo == SIGSEGV);
        check_unavailable(*sb);
    }
    PASS();

    TEST("abort");
    {
        auto sb = make();
        sb->call<void()>("crash_abort");
        assert(sb->fault_info().kind != Kind::None);
        check_unavailable(*sb);
    }
    PASS();

    TEST("exit");
    {
        auto sb = make();
        sb->call<void(int)>("crash_exit", 3);
        auto f = sb->fault_info();
        assert(f.kind == Kind::Exit);
        assert(f.code == 3);
        check_unavailable(*sb);
    }
    PASS();

    TEST("misusing a runtime call");
    {
        auto sb = make();
        assert(sb->call<long()>("misuse_pause") == 0);
        assert(sb->fault_info().kind == Kind::Runtime);
        check_unavailable(*sb);
        auto sb2 = make();
        std::thread worker([&]() {
            assert(sb2->call<long()>("misuse_pause") == 0);
        });
        worker.join();
        assert(sb2->fault_info().kind == Kind::Runtime);
        check_unavailable(*sb2);
    }
    PASS();

    TEST("fault in a call made from a callback");
    {
        auto sb = make();
        nested_sb = sb.get();
        auto cb = sb->register_callback(nested_crash_cb);
        // The enclosing call ends too, rather than returning cb(x) + 1.
        assert(sb->call<int(int (*)(int), int)>("call_callback",
                                                cb.unsafe_unverified(), 1) == 0);
        check_unavailable(*sb);
    }
    PASS();

    TEST("CallContext values survive a fault");
    {
        auto sb = make();
        auto ctx = sb->context();
        int x = 7;
        auto p = ctx.in(x);
        sb->call<int(int)>("crash_null", 0);
        assert(sb->faulted());
        assert(*p == 7);
    }
    PASS();

    TEST("other threads run until they leave the sandbox");
    {
        auto sb = make();
        // The worker sets flags[0] once it is in the sandbox, and returns once
        // flags[1] is set.
        auto flags = sb->alloc<int>(2);
        assert(flags);
        flags[0] = 0;
        flags[1] = 0;
        int result = -1;
        std::thread worker([&]() {
            result = sb->call<int(int*)>("spin", flags);
            // Calls after the fault do not run.
            assert(sb->call<int(int, int)>("add", 1, 2) == 0);
        });
        while (!reinterpret_cast<volatile int*>(flags.data())[0])
            std::this_thread::yield();
        assert(sb->call<int(int)>("crash_null", 0) == 0);
        assert(sb->faulted());
        reinterpret_cast<volatile int*>(flags.data())[1] = 1;
        worker.join();
        assert(result == 42);
        check_unavailable(*sb);
    }
    PASS();

    TEST("other threads leave at their next system call");
    {
        auto sb = make();
        // The worker sets flags[0] once it is in the sandbox, and returns once
        // flags[1] is set.
        auto flags = sb->alloc<int>(2);
        assert(flags);
        flags[0] = 0;
        flags[1] = 0;
        int result = -1;
        std::thread worker([&]() {
            result = sb->call<int(int*)>("spin_syscall", flags);
        });
        while (!reinterpret_cast<volatile int*>(flags.data())[0])
            std::this_thread::yield();
        assert(sb->call<int(int)>("crash_null", 0) == 0);
        // flags[1] is never set: the worker's call ends because of the fault.
        worker.join();
        assert(result == 0);
        check_unavailable(*sb);
    }
    PASS();

    TEST("a thread that first calls in after the fault");
    {
        auto sb = make();
        sb->call<int(int)>("crash_null", 0);
        std::thread worker([&]() {
            auto ctx = sb->context();
            int x = 7;
            assert(sb->call<int(const int*)>(ctx, "read_int", ctx.in(x)) == 0);
            check_unavailable(*sb);
        });
        worker.join();
    }
    PASS();

    TEST("fault on a worker thread");
    {
        auto sb = make();
        std::thread worker([&]() {
            assert(sb->call<int(int)>("crash_null", 0) == 0);
            assert(sb->faulted());
        });
        worker.join();
        check_unavailable(*sb);
    }
    PASS();

    // Threads that the library creates, which only the full configuration
    // supports.
    TEST("a call that waits for a thread that faults returns");
    {
        auto sb = make();
        int r = sb->call<int(int)>("join_crashing_thread", 1);
        if (r == -1) {
            SKIP("the library cannot create threads");
        } else {
            assert(r == 0);
            check_unavailable(*sb);
            PASS();
        }
    }

    TEST("a faulted sandbox with a waiting thread can be destroyed");
    {
        auto sb = make();
        if (sb->call<int(int)>("start_idle_thread", 1) == -1) {
            SKIP("the library cannot create threads");
        } else {
            assert(sb->call<int(int)>("crash_null", 0) == 0);
            check_unavailable(*sb);
            PASS();
        }
    }

    TEST("a library thread exiting the library faults it");
    {
        auto sb = make();
        if (sb->call<int(int)>("start_exiting_thread", 4) == -1) {
            SKIP("the library cannot create threads");
        } else {
            for (int i = 0; i < 5000 && !sb->faulted(); i++)
                usleep(1000);
            auto f = sb->fault_info();
            assert(f.kind == Kind::Exit);
            assert(f.code == 4);
            check_unavailable(*sb);
            PASS();
        }
    }

    TEST("a faulted sandbox can be replaced");
    {
        for (int i = 0; i < 20; i++) {
            auto sb = make();
            sb->call<int(int)>("crash_null", 0);
            check_unavailable(*sb);
        }
        auto sb = make();
        assert(sb->call<int(int, int)>("add", 20, 22) == 42);
    }
    PASS();

    TEST("a fault during initialization fails create");
    {
        sbox::CreateOptions opts;
        opts.recover_faults = true;
        auto sb = Sb::create("./faultlib_init.lfi", opts);
        assert(!sb);
        // Exiting with status 0 counts as a fault too.
        sb = Sb::create("./faultlib_exit.lfi", opts);
        assert(!sb);
    }
    PASS();

    assert(bystander->call<int(int, int)>("add", 40, 2) == 42);

    TEST_SUMMARY();
    return 0;
}
