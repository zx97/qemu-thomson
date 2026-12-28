# Overlay

Files here are copied into the QEMU tree by `../scripts/apply.sh`, preserving
their path relative to the QEMU root. The overlay README is skipped.

Planned content (M0/M1):

```
target/6809/            CPU + TCG frontend + gdbstub
hw/thomson/             machines, video, PIA, 6846, FDC
hw/display/thomson*     if the video device lives outside hw/thomson
disas/6809.c            disassembler
include/hw/thomson/     public headers
```

Do not put GPLv3 files here. Only our GPLv2 code and BSD-3-Clause ports with
their original headers.
