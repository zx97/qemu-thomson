m6809_ss = ss.source_set()
m6809_ss.add(files(
  'translate.c',
  'helper.c',
  'cpu.c'))

target_arch += {'6809': m6809_ss}

m6809_common_system_ss = ss.source_set()
m6809_common_system_ss.add(files('gdbstub.c', 'machine.c'))

target_common_system_arch += {'6809': m6809_common_system_ss}
