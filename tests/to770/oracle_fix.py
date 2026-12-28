#!/usr/bin/env python3
"""Correct MC6809 behaviour in the external Pulsar II Python core.

The project's `tools/m6809.py` applies the Z-flag rule to all four LEA
instructions.  The MC6809 reference manual (`6x09reference.pdf`, "Load
Effective Address") states the opposite:

    The LEAS and LEAU instructions do not affect any of the Condition Code
    flags.  The LEAX and LEAY instructions set the Z flag when the effective
    address is 0 and clear it otherwise.

MAME (`base6x09.lst`: `LEA_xy` sets CC_Z, `LEA_us` does not) and the dc6809
core ("/*CC not set*/" for opcodes $32/$33) agree.  Without this correction
the oracle diverges from real hardware: Pulsar II's terrain painter starts to
differ at frame 40 only because of that flag.

The fix is applied at import time so the external project stays untouched; the
upstream patch is a one-liner in `CPU.execute`.
"""

import m6809  # noqa: E402  (the external core, already on sys.path)

_original_execute = m6809.CPU.execute


def _execute(self, insn, raw):
    # LEAS/LEAU: load the effective address, leave every flag alone.
    if insn.mnem in ("LEAS", "LEAU"):
        ea = self.index_ea(raw, 1)
        if insn.mnem == "LEAS":
            self.s = ea
        else:
            self.u = ea
        return
    return _original_execute(self, insn, raw)


if not getattr(m6809.CPU, "_thomson_lea_fixed", False):
    m6809.CPU.execute = _execute
    m6809.CPU._thomson_lea_fixed = True
