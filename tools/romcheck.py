#!/usr/bin/env python3
"""Check user-supplied MAME ROM files for the Thomson machines.

Usage:
    tools/romcheck.py list
    tools/romcheck.py <machine> [role=path ...]

For each role the path is taken from (in order) the command line, the
environment variable (TO8D_BIOS, MO6_BASIC, ...), $THOMSON_DATA/<default>,
or the checkout's testdata/<default>.  The expected dumps and CRCs are those
listed in docs/roms.md.
"""
import os
import pathlib
import sys
import zlib

ROOT = pathlib.Path(__file__).resolve().parent.parent


def data_dirs():
    dirs = []
    if os.environ.get("THOMSON_DATA"):
        dirs.append(pathlib.Path(os.environ["THOMSON_DATA"]))
    xdg = os.environ.get("XDG_DATA_HOME") or os.path.join(
        os.path.expanduser("~"), ".local", "share")
    dirs.append(pathlib.Path(xdg) / "thomson-emu")
    dirs.append(ROOT / "testdata")
    dirs.append(ROOT)
    return dirs


# machine -> role -> (env, description, default relative path, checks)
# checks: list of (size, [('crc', expected)] or [('halves', lo, hi)])
MACHINES = {
    "to770": {
        "monitor": ("TO770_ROM",
                    "TO7/70 monitor (MAME to770.i29 or the 6 KB 6846+monitor dump)",
                    "to770/to770.rom", [
                        (0x1000, [("crc", 0x1ede9310)]),
                        (0x1800, [("halves", 0x39d74cec, 0x1ede9310)]),
                    ]),
        "basic": ("TO770_CART",
                  "TO7/70 BASIC 1.0 cartridge (MAME mb 90.001.bin)",
                  "to770/basic.m7",
                  [(0x4000, [("crc", 0x56d03129)])]),
    },
    "mo5": {
        "basic": ("MO5_BASIC", "MO5 BASIC/monitor (MAME mo5.i04)",
                  "mo5/basic.rom", [(0x4000, [("crc", 0x237c60bf)])]),
        "ext": ("CD90_640_ROM",
                "CD 90-640 controller (MAME mo5.zip cd90-640.rom)",
                "mo5/cd90-640.rom", [(1984, [("crc", 0x5114c0a5)])]),
    },
    "mo6": {
        "basic": ("MO6_BASIC",
                  "MO6 internal ROM (MAME basic1.iw01 + basic128.iw02)",
                  "mo6/basic.rom",
                  [(0x10000, [("halves", 0xe04c98fc, 0xf523ba0e)])]),
        "ext": ("CD90_640_ROM",
                "CD 90-640 controller (MAME mo5.zip cd90-640.rom)",
                "mo5/cd90-640.rom", [(1984, [("crc", 0x5114c0a5)])]),
    },
    "pro128": {
        "basic": ("PRO128_BASIC",
                  "PC 128 internal ROM (MAME pro128.iw01 + basico.iw02)",
                  "pro128/basic.rom",
                  [(0x10000, [("halves", 0xc5896603, 0x7c9a0174)])]),
        "ext": ("CD90_640_ROM",
                "CD 90-640 controller (MAME mo5.zip cd90-640.rom)",
                "mo5/cd90-640.rom", [(1984, [("crc", 0x5114c0a5)])]),
    },
    "to8d": {
        "bios": ("TO8D_BIOS", "TO8D monitor (MAME to8d.iw17)",
                 "to8/to8d.rom", [(0x4000, [("crc", 0x15fd82d5)])]),
        "basic": ("TO8D_BASIC", "TO8D BASIC (MAME basic.iw15)",
                  "to8/basic.rom", [(0x10000, [("crc", 0xffff0512)])]),
    },
    "to8": {
        "bios": ("TO8_BIOS", "TO8 monitor (MAME to8.iw17)",
                 "to8/to8.rom", [(0x4000, [("crc", 0xc2610c13)])]),
        "basic": ("TO8_BASIC",
                  "TO8 BASIC (MAME basic512.iw16 + basic1.iw15)",
                  "to8/basic.rom",
                  [(0x10000, [("halves", 0xf45e3592, 0x2f4f61fc)])]),
    },
    "to9p": {
        "monitor": ("TO9P_MONITOR", "TO9+ monitor (MAME monitor.iw12)",
                    "to9p/monitor.rom", [(0x4000, [("crc", 0x9e007126)])]),
        "basic": ("TO9P_BASIC",
                  "TO9+ software ROM (basic512.iw13 + basic1.iw14)",
                  "to9p/basic.rom",
                  [(0x10000, [("halves", 0xf45e3592, 0x31f44ec6)])]),
    },
}
REQUIRED = {
    "to770": ["monitor"],
    "mo5": ["basic"],
    "mo6": ["basic"],
    "pro128": ["basic"],
    "to8d": ["bios", "basic"],
    "to8": ["bios", "basic"],
    "to9p": ["monitor", "basic"],
}


def crc32(data):
    return zlib.crc32(data) & 0xffffffff


def find_default(relative):
    for base in data_dirs():
        candidate = base / relative
        if candidate.exists():
            return str(candidate)
    return ""


def check_file(path, checks):
    try:
        data = open(path, "rb").read()
    except OSError as exc:
        return "cannot read: %s" % exc
    for wanted_size, variants in checks:
        if len(data) != wanted_size:
            continue
        for kind, *args in variants:
            if kind == "crc" and crc32(data) == args[0]:
                return None
            if kind == "halves" and \
               crc32(data[:0x8000]) == args[0] and \
               crc32(data[0x8000:0x10000]) == args[1]:
                return None
            if kind == "halves" and wanted_size == 0x1800 and \
               crc32(data[:0x800]) == args[0] and \
               crc32(data[0x800:]) == args[1]:
                return None
    if len(data) >= 0x10000:
        actual = "halves %08x %08x" % (crc32(data[:0x8000]),
                                       crc32(data[0x8000:0x10000]))
    else:
        actual = "crc %08x, %d bytes" % (crc32(data), len(data))
    expect = []
    for wanted_size, variants in checks:
        for kind, *args in variants:
            if kind == "crc":
                expect.append("crc %08x (%d bytes)" % (args[0], wanted_size))
            else:
                expect.append("halves %08x %08x" % (args[0], args[1]))
    return "wrong image (%s; expected %s)" % (actual, ", ".join(expect))


def check_machine(machine, overrides, quiet=False):
    if machine not in MACHINES:
        print("romcheck: unknown machine '%s' (known: %s)" %
              (machine, " ".join(sorted(MACHINES))), file=sys.stderr)
        return False
    ok = True
    for role, (env, desc, default, checks) in MACHINES[machine].items():
        path = overrides.get(role) or os.environ.get(env) or ""
        if not path:
            path = find_default(default)
        required = role in REQUIRED[machine]
        if not path:
            if required:
                print("romcheck: %s: missing %s; set %s, put it in "
                      "testdata/%s, or pass %s=FILE" %
                      (machine, desc, env, default, role), file=sys.stderr)
                ok = False
            continue
        if not os.path.exists(path):
            print("romcheck: %s: %s: file not found: %s" %
                  (machine, desc, path), file=sys.stderr)
            ok = False
            continue
        err = check_file(path, checks)
        if err:
            print("romcheck: %s: %s (%s): %s" %
                  (machine, desc, path, err), file=sys.stderr)
            ok = False
        elif not quiet:
            print("romcheck: %s %s OK (%s)" % (machine, role, path))
    if ok and not quiet:
        print("romcheck: %s OK" % machine)
    return ok


def main(argv):
    if not argv or argv[0] in ("-h", "--help"):
        print(__doc__)
        return 0
    if argv[0] == "list":
        for machine in sorted(MACHINES):
            req = ",".join(REQUIRED[machine])
            opt = ",".join(r for r in MACHINES[machine]
                           if r not in REQUIRED[machine])
            print("%-8s required=%-12s optional=%s" % (machine, req, opt))
        return 0
    machine = argv[0]
    overrides = {}
    for arg in argv[1:]:
        if "=" in arg:
            k, v = arg.split("=", 1)
            overrides[k] = v
    return 0 if check_machine(machine, overrides) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
