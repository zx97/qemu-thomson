#!/usr/bin/env python3
"""Check that the 6846 buzzer produces sound while Pulsar II runs.

QEMU is started with the WAV audio backend and the game is put in play.  The
test hook exits directly, so the WAV header sizes stay zero; the PCM payload
(16-bit mono, 44.1 kHz, after the 44-byte header) is parsed as is.

The threshold is deliberately loose: the tone frequency depends on how fast
the guest runs relative to the host audio clock, but the signal must not be
silence.
"""

import math
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
QEMU = ROOT / "qemu-thomson/upstream/build/qemu-system-6809"
MONITOR = ROOT / "testdata/to770/to770.rom"
GAME = ROOT / "testdata/pulsar/PULSAR.bin"


def main(argv):
    if not QEMU.exists() or not MONITOR.exists() or not GAME.exists():
        print("to770 audio: SKIP (emulator, monitor or game image missing)")
        return 0

    tmp = Path(tempfile.mkdtemp(prefix="to770-audio-", dir="/dev/shm"))
    try:
        return run_audio(tmp)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def run_audio(tmp):
    script = tmp / "keys.txt"
    script.write_text("1000 down FIRE\n1100 up FIRE\n"
                      "2000 down FIRE\n2100 up FIRE\n"
                      "3000 down FIRE\n3100 up FIRE\n")
    wav = tmp / "pulsar.wav"
    if wav.exists():
        wav.unlink()

    env = dict(os.environ)
    env.update({
        "TO770_RUN": str(GAME),
        "TO770_KEY_SCRIPT": str(script),
        "TO770_DUMP_MS": "4000",
    })
    subprocess.run([str(QEMU), "-M", "to770", "-bios", str(MONITOR),
                    "-display", "none",
                    "-accel", "tcg,one-insn-per-tb=on",
                    "-icount", "shift=10",
                    "-audio", "wav,path=%s" % wav],
                   env=env, stdout=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL, check=False)

    if not wav.exists():
        print("to770 audio: FAIL (no WAV output)", file=sys.stderr)
        return 1
    data = wav.read_bytes()[44:]
    frames = len(data) // 2
    if frames == 0:
        print("to770 audio: FAIL (empty WAV)", file=sys.stderr)
        return 1
    samples = struct.unpack("<%dh" % frames, data[:frames * 2])
    nonzero = sum(1 for s in samples if s)
    rms = math.sqrt(sum(s * s for s in samples) / frames)
    changes = sum(1 for i in range(1, frames)
                  if (samples[i - 1] < 0) != (samples[i] < 0))

    if nonzero < 1000 or rms < 100.0 or changes < 5:
        print(f"to770 audio: FAIL (nonzero={nonzero} rms={rms:.0f} "
              f"changes={changes})", file=sys.stderr)
        return 1
    print(f"to770 audio: PASS ({nonzero} samples, rms {rms:.0f}, "
          f"{changes} edges)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
