thomson6809_ss = ss.source_set()
thomson6809_ss.add(files('6809_machine.c'))
# TO7/70 board: machine, video/keyboard device, MC6846 timer/audio.
thomson6809_ss.add(files('../thomson/to770.c',
                         '../thomson/to770_video.c',
                         '../thomson/to8.c',
                         '../thomson/mc6846.c',
                         '../thomson/thmfc1.c',
                         '../thomson/sddrive.c',
                         '../thomson/cd90_640.c',
                         '../thomson/cassette.c',
                         '../thomson/to9_kbd.c',
                         '../thomson/mo5.c',
                         '../thomson/mo6.c',
                         '../thomson/vmstate.c',
                         '../thomson/clipboard.c',
                         '../thomson/media.c'))

hw_arch += {'6809': thomson6809_ss}
