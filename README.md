# qemu-thomson

QEMU port of the Thomson MO/TO 8-bit family (Motorola 6809E).

Machines: `mo5`, `mo6`, `pro128` (alias `pc128`), `to770`, `to8`, `to8d`,
`to9p`; `thomson-6809` is a bare 6809 test machine.

## Build

```sh
qemu-thomson/scripts/fetch-qemu.sh    # QEMU v11.1.4 into qemu-thomson/upstream/
qemu-thomson/scripts/apply.sh         # overlay + patch series
qemu-thomson/scripts/build.sh         # qemu-system-6809
```

`qemu-thomson/README.md` lists the build requirements and the fork layout.

## Run

```sh
./thomson list                        # machines and launchers
./thomson check <machine>             # verify ROM files (CRC32)
./thomson <machine> [file] [qemu args]
./thomson ui                          # text interface (ROMs, config, states)
./play-mo5.sh [file.k7|file.fd]       # per-machine launchers
./install.sh --prefix ~/.local        # binary, launchers, docs
tests/run_all.sh                      # test suites
```

## ROM files and program formats

ROM files, CRC32 checksums, accepted program formats, data directories and
environment variables: [`docs/roms.md`](docs/roms.md).

## Licence

GPLv2 for the QEMU overlay, patches, launchers, tools and tests;
BSD-3-Clause for the MAME-derived files in `qemu-thomson/overlay/` (see
`NOTICE`).  No Thomson ROM or program image is included; all ROM, firmware
and media files are supplied by the user.
