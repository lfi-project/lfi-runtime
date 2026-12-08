lfiv_opts = ['arch=' + archmap[cpu],
  'ctxreg_tp_offset=' + get_option('ctxreg_tp_offset').to_string()]
lfiv = subproject('lfi-verifier', default_options: lfiv_opts).get_variable('lfiv').as_link_whole()

srcs = files(
  'core.c',
  'error.c',
  'log.c',
  'box.c',
  'ctx.c',
  'trampoline.c',
  'fault.c',
  'arch_asm.c',
  'boxmap.c',
  'extalloc.c',
  'mmap/mmap.cpp',
  'mmap/mmap_c.cpp',
)

if get_option('stores_only')
  defines += ['-DSTORES_ONLY']
endif
if get_option('assume_fixed_fpctrl')
  defines += ['-DASSUME_FIXED_FPCTRL']
endif

subdir('arch/' + archmap[cpu])

liblfi_core = static_library(
  'lfi-core',
  srcs,
  c_args: c_args_warnings + defines,
  cpp_args: defines,
  dependencies: [lfiv],
  install: true,
  include_directories: include_directories('include', 'arch/' + archmap[cpu]),
)

lfi_core = declare_dependency(link_with: liblfi_core, include_directories: include_directories('include'))

install_headers('include/lfi_core.h')
install_headers('include/lfi_arch.h')

subdir('test')
