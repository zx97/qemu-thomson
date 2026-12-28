#!/usr/bin/env python3
"""Read and edit the Thomson emulator shell config file.

The config is a plain shell file sourced by the `thomson` launcher, holding
environment variables (TO8D_BIOS, MO6_BASIC, TO770_SPEED, ...).  Editing it
with this tool keeps values properly shell-quoted.

Usage:
    thomson_config.py path
    thomson_config.py show
    thomson_config.py get KEY
    thomson_config.py set KEY VALUE
    thomson_config.py unset KEY
"""
import os
import re
import shlex
import sys
from pathlib import Path

LINE_RE = re.compile(r"^\s*(?:export\s+)?([A-Za-z_][A-Za-z0-9_]*)=(.*)$")


def config_path():
    if os.environ.get("THOMSON_CONFIG"):
        return Path(os.environ["THOMSON_CONFIG"])
    xdg = os.environ.get("XDG_CONFIG_HOME") or os.path.join(
        os.path.expanduser("~"), ".config")
    return Path(xdg) / "thomson-emu.conf"


def read_entries(path):
    """Return list of (key or None, raw line) preserving comments/order."""
    entries = []
    if not path.exists():
        return entries
    for raw in path.read_text().splitlines():
        m = LINE_RE.match(raw)
        if m and not raw.lstrip().startswith("#"):
            entries.append((m.group(1), raw))
        else:
            entries.append((None, raw))
    return entries


def get_value(path, key):
    for k, raw in read_entries(path):
        if k == key:
            m = LINE_RE.match(raw)
            try:
                parts = shlex.split(m.group(2))
                return parts[0] if parts else ""
            except ValueError:
                return m.group(2).strip()
    return None


def set_value(path, key, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    entries = read_entries(path)
    new_line = "%s=%s" % (key, shlex.quote(value))
    replaced = False
    out = []
    for k, raw in entries:
        if k == key:
            if not replaced:
                out.append(new_line)
                replaced = True
            continue
        out.append(raw)
    if not replaced:
        out.append(new_line)
    path.write_text("\n".join(out) + "\n")


def unset_value(path, key):
    if not path.exists():
        return
    entries = [raw for k, raw in read_entries(path) if k != key]
    path.write_text("\n".join(entries) + "\n")


def show(path):
    print("config: %s" % path)
    if path.exists():
        text = path.read_text().rstrip("\n")
        if text:
            print(text)
    else:
        print("(not created yet)")


def main(argv):
    path = config_path()
    if not argv or argv[0] in ("-h", "--help"):
        print(__doc__)
        return 0
    cmd = argv[0]
    if cmd == "path":
        print(path)
    elif cmd == "show":
        show(path)
    elif cmd == "get" and len(argv) == 2:
        val = get_value(path, argv[1])
        if val is None:
            return 1
        print(val)
    elif cmd == "set" and len(argv) == 3:
        set_value(path, argv[1], argv[2])
    elif cmd == "unset" and len(argv) == 2:
        unset_value(path, argv[1])
    else:
        print(__doc__, file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
