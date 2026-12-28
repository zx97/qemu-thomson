# qemu-thomson — QEMU fork

Target: **QEMU v11.1.4**.  The fork is a QEMU tree plus an overlay and a patch
series.  User documentation is at the repository root (`README.md`,
`docs/roms.md`).

## Layout

```
qemu-thomson/
  scripts/fetch-qemu.sh   shallow clone into upstream/, branch `thomson`
  scripts/apply.sh        copy overlay/, apply patches/
  scripts/build.sh        configure + build in the dev distrobox container
  overlay/                files added to the QEMU tree
                          target/6809 (CPU), hw/6809 (test machine),
                          hw/thomson (machines, video, storage, vmstate),
                          block/sap.c, configs/
  patches/                numbered patches against upstream
  upstream/               the QEMU checkout (git-ignored, created by fetch)
```

## Build

```sh
./scripts/build.sh          # incremental
./scripts/build.sh --clean  # wipe build/ and reconfigure
```

`build.sh` re-execs itself through `dev-run` when run on the immutable host
and uses only the Fedora `-devel` packages of the `dev` container (glib2,
pixman, zlib, libpng, libjpeg-turbo, sdl2-compat, gtk3, libgcrypt,
libgpg-error, libseccomp, meson, ninja, gcc).  It sets `SOURCE_DATE_EPOCH`
from the last commit.  From the container directly it runs as-is.

## Test and run

```sh
tests/run_all.sh            # every suite
./thomson list              # unified launcher
./thomson ui                # text UI: ROM check, config, launch, states
```

`scripts/apply.sh` overwrites `upstream/` copies of the overlay files: edit
`overlay/`, never `upstream/`.

## Rules

- One porting source per file, noted in the header (MAME files, BSD-3-Clause,
  see `NOTICE`).
- No GPLv3 code from external reference emulators in the QEMU tree.
- Every device is serialised in `hw/thomson/vmstate.c` (or has its own
  VMState description).
- `-icount shift=0` must be deterministic: no host clock in devices.
