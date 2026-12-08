tests = [
  'test_init.c',
  'test_box.c',
  'test_ctx.c',
  'test_mmap.c',
  'test_aslr.c',
]

# Add architecture-specific tests
if cpu != 'riscv64'
  tests += ['test_trampoline.c', 'test_trampoline_clone.c',
    'test_callback_abort.c', 'test_boxgrow.c', 'test_ctxreg_rtcalls.c',
    'test_fault.c']
endif

# Segue (and thus segue_cache_gs) is x86-64 only.
if cpu == 'x86_64' and get_option('enable_segue')
  tests += ['test_segue_multibox.c']
endif

if cpu == 'x86_64'
  tests += ['test_fpstate.c', 'test_fpargs.c']
elif cpu == 'aarch64'
  tests += ['test_fpcr.c', 'test_fpargs.c']
endif

foreach t : tests
  test(t, executable(
    t + '.elf',
    t,
    c_args: defines,
    dependencies: [lfi_core],
  ), suite: ['core'])
endforeach
