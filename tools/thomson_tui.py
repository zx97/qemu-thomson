#!/usr/bin/env python3
"""Text user interface for the Thomson emulator.

Features:
  - list machines and check their ROMs (ROM/config manager)
  - edit ROM paths into the launcher config (~/.config/thomson-emu.conf)
  - launch a machine with an optional media file
  - list and delete save-state files used by the F11 / Shift+F11 hotkeys

Run it from a terminal (`./thomson ui`) or pipe choices to it for scripts.
"""
import os
import pathlib
import subprocess
import sys
import time

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import romcheck  # noqa: E402
import thomson_config  # noqa: E402

MACHINE_CHOICES = [
    ("to770", "TO7/70 (monitor, optional BASIC 1.0 cartridge)"),
    ("mo5", "MO5 (BASIC 1.0)"),
    ("mo6", "MO6 (menu, BASIC 128 / 1.0)"),
    ("pro128", "PC 128 (Italian menu, SIMIV BASIC)"),
    ("to8d", "TO8D (menu, BASIC 512 / 1.0, HCL demo)"),
    ("to9p", "TO9+ (menu, BASIC 512, SDDRIVE)"),
    ("pulsar", "Pulsar II game (TO7/70)"),
    ("hcl", "HCL Mega Demo (TO8D)"),
    ("shadow", "In the Shadow of the Thomson (TO8D)"),
]

# machine -> (launcher name, config keys)
MACHINE_META = {
    "to770": ("to770", "TO770_ROM TO770_CART"),
    "mo5": ("mo5", "MO5_BASIC CD90_640_ROM"),
    "mo6": ("mo6", "MO6_BASIC CD90_640_ROM"),
    "pro128": ("pro128", "PRO128_BASIC CD90_640_ROM"),
    "to8d": ("to8d", "TO8D_BIOS TO8D_BASIC"),
    "to9p": ("to9p", "TO9P_MONITOR TO9P_BASIC"),
    "pulsar": ("pulsar", "TO770_ROM TO770_PULSAR_BIN"),
    "hcl": ("hcl", "TO8D_BIOS TO8D_BASIC"),
    "shadow": ("shadow", "TO8D_BIOS TO8D_BASIC"),
}


def find_launcher():
    for cand in (str(ROOT / "thomson"),
                 str(pathlib.Path(sys.argv[0]).resolve().parent / "thomson")):
        if os.access(cand, os.X_OK):
            return cand
    return "thomson"


def state_dir():
    base = os.environ.get("THOMSON_STATE_DIR")
    if base:
        return pathlib.Path(base)
    xdg = os.environ.get("XDG_DATA_HOME") or os.path.join(
        os.path.expanduser("~"), ".local", "share")
    return pathlib.Path(xdg) / "thomson-emu" / "states"


# Launchers whose ROM needs are those of another machine.
DEPS = {"pulsar": "to770", "hcl": "to8d", "shadow": "to8d"}


def rom_ok(machine):
    machine = DEPS.get(machine, machine)
    return romcheck.check_machine(machine, {}, quiet=True)


def check_all():
    print("\nMachine ROM check")
    print("-----------------")
    for machine, desc in MACHINE_CHOICES:
        status = "OK" if rom_ok(machine) else "MISSING/WRONG"
        print("  %-7s %-13s %s" % (machine, status, desc))
    print()


def pick_machine(prompt="Machine"):
    print("Machines:")
    for i, (machine, desc) in enumerate(MACHINE_CHOICES, 1):
        mark = " [OK]" if rom_ok(machine) else " [!!]"
        print("  %d) %-7s %s%s" % (i, machine, desc, mark))
    try:
        choice = input("%s (number or name, empty=cancel): " % prompt).strip()
    except EOFError:
        return None
    if not choice:
        return None
    if choice.isdigit():
        idx = int(choice)
        if 1 <= idx <= len(MACHINE_CHOICES):
            return MACHINE_CHOICES[idx - 1][0]
        return None
    for machine, _ in MACHINE_CHOICES:
        if choice == machine:
            return machine
    print("Unknown machine.")
    return None


def launch(machine):
    launcher = find_launcher()
    status = "OK" if rom_ok(machine) else "MISSING/WRONG"
    print("Machine %s: ROMs %s" % (machine, status))
    if status != "OK":
        print("Use option 3 (Configure ROM paths) first.")
        return
    try:
        media = input("Media file (leave empty for none): ").strip()
    except EOFError:
        media = ""
    if media and not os.path.exists(media):
        print("File not found: %s" % media)
        return
    cmd = [launcher, machine]
    if media:
        cmd.append(media)
    print("Running:", " ".join(cmd))
    try:
        subprocess.call(cmd)
    except OSError as exc:
        print("Launch failed: %s" % exc)


def configure():
    machine = pick_machine("Machine to configure")
    if machine is None or machine not in romcheck.MACHINES:
        return
    path = thomson_config.config_path()
    print("Config file: %s" % path)
    for role, (env, desc, default, checks) in \
            romcheck.MACHINES[machine].items():
        cur = os.environ.get(env) or thomson_config.get_value(path, env) \
            or romcheck.find_default(default) or ""
        print("\n%s (%s)" % (desc, role))
        print("  variable: %s" % env)
        print("  current : %s" % (cur or "(unset)"))
        if cur and os.path.exists(cur):
            err = romcheck.check_file(cur, checks)
            print("  check   : %s" % ("OK" if err is None else err))
        try:
            new = input("New path (empty to keep): ").strip()
        except EOFError:
            new = ""
        if new:
            if not os.path.exists(new):
                print("File not found: %s" % new)
                continue
            err = romcheck.check_file(new, checks)
            if err:
                print("Warning: %s" % err)
            thomson_config.set_value(path, env, new)
            print("Saved %s in %s" % (env, path))


def states():
    sdir = state_dir()
    print("\nSave states: %s" % sdir)
    print("Hotkeys in the emulator: F11 = save, Shift+F11 = load "
          "(snapshot name: TO770_STATE_NAME, default 'quick').")
    files = sorted(sdir.glob("*.qcow2")) if sdir.exists() else []
    if not files:
        print("No state files yet.")
        return
    for i, f in enumerate(files, 1):
        st = f.stat()
        when = time.strftime("%Y-%m-%d %H:%M", time.localtime(st.st_mtime))
        print("  %d) %-12s %6.1f MiB  %s" % (
            i, f.name, st.st_size / (1024 * 1024), when))
    try:
        choice = input("Delete a state file (number, empty=none): ").strip()
    except EOFError:
        return
    if choice.isdigit() and 1 <= int(choice) <= len(files):
        target = files[int(choice) - 1]
        target.unlink()
        print("Deleted %s" % target)


def main():
    print("Thomson MO/TO emulator - TUI")
    while True:
        print("\n1) Launch a machine")
        print("2) Check ROMs")
        print("3) Configure ROM paths")
        print("4) Save states")
        print("5) Show config file")
        print("6) Quit")
        try:
            choice = input("Choice: ").strip()
        except EOFError:
            print()
            return 0
        if choice == "1":
            machine = pick_machine()
            if machine:
                launch(machine)
        elif choice == "2":
            check_all()
        elif choice == "3":
            configure()
        elif choice == "4":
            states()
        elif choice == "5":
            thomson_config.show(thomson_config.config_path())
        elif choice in ("6", "q", "quit", ""):
            return 0
        else:
            print("Unknown choice.")


if __name__ == "__main__":
    sys.exit(main())
