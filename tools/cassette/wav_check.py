#!/usr/bin/env python3
"""Replay the MO5 ROM deserialiser ($F168) on a reference .wav cassette.

This is the ground truth for hw/thomson/cassette.c's wire model: the .wav
is what DCMOK7 puts on the tape, and $F168 is exactly how the MO5 reads it.
  $F168  wait for a front, wait 0.63 bit, compare with the previous sample
  $F181  eight calls, MSB first
so a 0 bit is a front at the boundary alone and a 1 bit is a boundary front
plus a mid-bit front.

  tools/cassette/wav_check.py testdata/mo5/pulsar-2_mo5.wav

prints the first bytes it decodes; the reference image must give sixteen
0x01, then 3C 5A 00 10 (the PULSAR2 namefile).
"""

import bisect
import sys
import wave

DEFAULT = "testdata/mo5/pulsar-2_mo5.wav"


def main(path):
    w = wave.open(path, "rb")
    rate = w.getframerate()
    pcm = [b - 128 for b in w.readframes(w.getnframes())]
    print("%s: %d Hz, %.1f s" % (path, rate, len(pcm) / rate))

    edges = [i for i in range(1, len(pcm))
             if (pcm[i - 1] > 0) != (pcm[i] > 0)]
    spb = rate / 1200.0
    delay = 0.63 * spb

    def next_edge(t):
        k = bisect.bisect_right(edges, t)
        return edges[k] if k < len(edges) else None

    def read_bit(t, st):
        e = next_edge(t)
        if e is None:
            return 1, t + spb
        t = e + delay
        cur = 1 if pcm[int(t)] > 0 else 0
        if cur != st["44"]:
            st["44"] = cur
            return 0, t
        return 1, t

    st = {"44": 1 if pcm[0] > 0 else 0}
    t = 0.0
    out = []
    for _ in range(20):
        v = 0
        for _ in range(8):
            b, t = read_bit(t, st)
            v = (v << 1) | b
        out.append(v)
    print("bytes:", " ".join("%02X" % b for b in out))
    print("expect: 01 x16, then 3C 5A 00 10 ...")


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else DEFAULT)
