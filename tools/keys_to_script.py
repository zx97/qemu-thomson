#!/usr/bin/env python3
"""Turn a TO770_INPUT_LOG capture into a TO770_KEY_SCRIPT file.

Run the emulator once with `TO770_INPUT_LOG=1`, play the demo by hand, then:

    tools/keys_to_script.py /dev/shm/keys.log > /dev/shm/keys.txt

The capture lines look like

    input qcode=o down=1 us=1234567

where `us` is the guest cycle counter (1 cycle = 1 us), so the replay keeps
the exact timing relative to the demo's execution, not to wall-clock time.
"""

import os
import re
import sys

# QKeyCode names (qapi) that the emulator's key-script parser knows under
# another name; everything else is passed through, since the lookup is
# case-insensitive.
RENAME = {
    "ret": "ENTER",
    "spc": "SPACE",
    "esc": "CLEAR",
    "shift_r": "SHIFT",
}

LINE = re.compile(r"key qcode=(\S+) down=([01]) us=(\d+) hash=([0-9a-f]+)")
HASH_LINE = re.compile(r"key qcode=(\S+) down=1 us=\d+ hash=([0-9a-f]+)")


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)

    by_hash = os.environ.get("HASH_SYNC") == "1"

    last_ms = -1
    for raw in open(sys.argv[1], encoding="latin-1"):
        if by_hash:
            m = HASH_LINE.search(raw)
            if not m:
                continue
            name, h = m.group(1), m.group(2)
            print(f"@{h} down {RENAME.get(name, name)}")
            continue
        m = LINE.search(raw)
        if not m:
            continue
        name, down, us = m.group(1), m.group(2), int(m.group(3))
        name = RENAME.get(name, name)
        ms = us // 1000
        if ms < last_ms:            # keep the script monotonic
            ms = last_ms
        last_ms = ms
        print(f"{ms} {'down' if down == '1' else 'up'} {name}")


if __name__ == "__main__":
    main()
