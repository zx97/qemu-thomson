# ROM files and program formats

## Data directories

ROM and controller firmware files are resolved, relative to the paths in the
tables below, in this order:

1. `$THOMSON_DATA`
2. `${XDG_DATA_HOME:-$HOME/.local/share}/thomson-emu`
3. `testdata/` in the source tree
4. `<prefix>/share/thomson-emu/` for an installed tree

No ROM, firmware or program image is included in this repository.

## ROM files

| Machine | Use | File | Size | CRC32 | Dump | Override |
|---|---|---|---|---|---|---|
| `to770` | monitor (required) | `to770/to770.rom` | 4096 | `1ede9310` | `to770.i29` | `TO770_ROM` |
| `to770` | monitor, 6 KB form | `to770/to770.rom` | 6144 | `39d74cec`, `1ede9310` | 2 KB MC6846 ROM + `to770.i29` | `TO770_ROM` |
| `to770` | BASIC 1.0 cartridge (optional; required to load a cassette) | `to770/basic.m7` | 16384 | `56d03129` | `mb 90.001.bin` | `TO770_CART` |
| `mo5` | BASIC/monitor (required) | `mo5/basic.rom` | 16384 | `237c60bf` | `mo5.i04` | `MO5_BASIC` |
| `mo6` | internal ROM (required) | `mo6/basic.rom` | 65536 | `e04c98fc`, `f523ba0e` | `basic1.iw01` + `basic128.iw02` | `MO6_BASIC` |
| `pro128` | internal ROM (required) | `pro128/basic.rom` | 65536 | `c5896603`, `7c9a0174` | `pro128.iw01` + `basico.iw02` | `PRO128_BASIC` |
| `to8d` | monitor (required) | `to8/to8d.rom` | 16384 | `15fd82d5` | `to8d.iw17` | `TO8D_BIOS` |
| `to8d` | BASIC (required) | `to8/basic.rom` | 65536 | `ffff0512` | `basic.iw15` | `TO8D_BASIC` |
| `to8` | monitor (required) | `to8/to8.rom` | 16384 | `c2610c13` | `to8.iw17` | `TO8_BIOS` |
| `to8` | BASIC (required) | `to8/basic.rom` | 65536 | `f45e3592`, `2f4f61fc` | `basic512.iw16` + `basic1.iw15` | `TO8_BASIC` |
| `to9p` | monitor (required) | `to9p/monitor.rom` | 16384 | `9e007126` | `monitor.iw12` | `TO9P_MONITOR` |
| `to9p` | BASIC (required) | `to9p/basic.rom` | 65536 | `f45e3592`, `31f44ec6` | `basic512.iw13` + `basic1.iw14` | `TO9P_BASIC` |
| `mo5`, `mo6`, `pro128` | CD 90-640 floppy controller | `mo5/cd90-640.rom` | 1984 | `5114c0a5` | `cd90-640.rom` (MAME `mo5.zip`) | `CD90_640_ROM` |

64 KB images hold two 32 KB halves concatenated; the CRC32 column gives the
low 32 KB half then the high 32 KB half.  `mo5.i04` is the 16 KB MO5
BASIC/monitor image.  `to8/basic.rom` has a different content for `to8d`
(`basic.iw15`) and `to8` (`basic512.iw16` + `basic1.iw15`); keep the matching
file.

`./thomson check <machine>` validates size and CRC32 of the files for
`to770`, `mo5`, `mo6`, `pro128`, `to8d`, `to8` and `to9p`.

## SD controller firmware

| Controller | File | Size | CRC32 | Override |
|---|---|---|---|---|
| SDDRIVE (TO8D, TO9+) | `sddrive/sddrive_control.bin` | 2048 | `1871146f` | `TO770_SDD_EEPROM`, `SDDRIVE_EEPROM` |
| SDDRIVE (TO8D, TO9+) | `sddrive/sddrive.sel` | 1969 | `32e808d0` | `TO770_SDD_SEL`, `SDDRIVE_SEL` |
| SDMOTO/SDDISK (MO5, MO6, PC 128) | `sddisk/sddisk_rom.bin` | 2048 | `527ee7f7` | `SDDISK_ROM`, `TO770_EXT` |
| SDMOTO/SDDISK (MO5, MO6, PC 128) | `sddisk/sddisk.sel` | 1670 | `e099d050` | `TO770_SDMOTO_SEL` |

## Program formats

Media paths are given on the command line (`./thomson <machine> <file>`,
`./play-*.sh <file>`), through the `Machine > Change Media...` menu, or with
the HMP command `media_change <path>`.  The extension selects the device.

| Format | Extension | Machines | Use |
|---|---|---|---|
| Raw floppy image | `.fd` | MO5, MO6, PC 128 (CD 90-640); TO8D, TO9+ (THMFC1) | Read/write disk image; geometry from image size (5.25" and 3.5") |
| Pukall floppy container | `.sap` | same as `.fd` | Read-only floppy side decoded by `block/sap.c` |
| Cassette block stream | `.k7` | all machines | Logical tape blocks; 1200 baud on MO5/MO6/PC 128, 900 baud on TO7/70 through monitor `K7$` (needs `to770/basic.m7` and BASIC 1.0) |
| Cassette waveform | `.wav` | MO5, MO6, PC 128, TO8D, TO9+ | PCM cassette signal; TO7/70 accepts `.k7` only |
| SD card image/stream | `.sd` | TO8D, TO9+ (SDDRIVE); MO5, MO6, PC 128 (SDMOTO/SDDISK) | 2560 KB disk image (four faces; each 256-byte sector followed by 256 bytes of `$FF`) or sequential CMD18 stream; needs the SD controller firmware above |
| MEMO7 cartridge | `.m7`, `.rom` | TO7/70, MO6, PC 128 | `-kernel` image, up to four 16 KB banks; default TO7/70 BASIC 1.0 is `to770/basic.m7` |
| Raw 6809 binary | `.bin` | `thomson-6809` test machine | `-kernel` load at address 0 |

Launchers:

```sh
./play-mo5.sh tape.k7                # MO5 cassette
./play-mo5.sh disk.fd                # MO5 5.25" floppy through CD 90-640
./play-to770.sh tape.k7 basic.m7     # TO7/70 cassette with BASIC 1.0
./play-to770.sh cart.m7              # TO7/70 MEMO7 cartridge
./play-to8d.sh disk.fd               # TO8D floppy
./play-to8d.sh image.sd              # TO8D SDDRIVE
./play-to9p.sh disk.sap              # TO9+ Pukall floppy
./play-sd-to9p.sh image.sd           # TO9+ SDDRIVE
```

## Sources, references and method

- QEMU v11.1.4 (GPLv2), target `6809-softmmu`.
- MAME source tree (BSD-3-Clause, <https://github.com/mamedev/mame>): ported
  files keep their `// license:BSD-3-Clause` and `// copyright-holders:`
  headers; see `NOTICE`.  Ported components: `m6809` CPU and disassembler
  (`m6809.cpp`, `6x09dasm.cpp`, `m6809.lst`), `6821pia`, `mc6846`,
  `thmfc1`, `wd_fdc`, and the Thomson machines/video/keyboard
  (`thomson.cpp`, `to_video.cpp`, `to_kbd.cpp`).
- Public Thomson hardware documentation: technical manuals (`Manuel
  technique`), monitor and BASIC documentation, MC6809 reference manual.
- Public SDMOTO/SDDISK/SDDRIVE interface and firmware documentation
  (Daniel Coulom, f1ac0).
- Reference emulators used for comparison during development: DCMO5, DCTO9P,
  DCTO8D, DCMOTO and Pulsar II.  They were run as separate processes and as
  black boxes; none of their source code, ROM dumps or program images is part
  of this repository or linked into QEMU.
- Method: implementation from the public documentation and the BSD-3-Clause
  MAME sources; validation by automated tests comparing the CPU registers,
  memory, video planes and screens against the reference emulators.
- No reverse engineering was performed: no ROM or emulator binary was
  disassembled, decompiled or modified; GPLv3 reference sources were read as
  documentation only.
