# Patches

Numbered patches against the QEMU base, applied with `git apply`.

Naming: `NNNN-short-topic.patch` (e.g. `0001-meson-add-6809-target.patch`).
Keep each patch small and self-contained; the overlay carries new files, the
patches carry modifications to existing QEMU files (meson, Kconfig, MAINTAINERS,
exec loop hooks, new target registration).
