#!/usr/bin/env python3
"""make_wav.py OUT.wav [--seed N] [--secs S]: a test recording for
compare.sh — mono 16-bit 3200 S/s, RTTY centred at 800 Hz (mark 715, space
885): contest overs at +10 … −10 dB SNR in 2500 Hz with noise-only gaps
between them, long enough for many 12-s windows and the tail window.

Uses tools/deeprtty_extract.py's synthesiser (rtty_audio, ita2_encode).
Part of IonoSpotter. GPL-3.0-or-later."""
import argparse
import importlib.util
import os
import sys
import wave

import numpy as np

here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("x", os.path.join(here, "..", "deeprtty_extract.py"))
x = importlib.util.module_from_spec(spec)
spec.loader.exec_module(x)

OVERS = [
    ("CQ TEST JA1ABC JA1ABC CQ", 10.0),
    ("JA1ABC DL5XYZ DL5XYZ", -4.0),
    ("DL5XYZ 599 015 015 DL5XYZ", 6.0),
    ("TU JA1ABC TEST", 0.0),
    ("OK1HRA/P OK1HRA/P", -8.0),
    ("OK1HRA/P 599 027 027", -10.0),
    ("RYRYRY THE QUICK BROWN FOX 1234567890", -6.0),
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--gap", type=float, default=1.3, help="noise between overs, s")
    a = ap.parse_args()
    rng = np.random.default_rng(a.seed)
    parts = []
    for text, snr in OVERS:
        parts.append(x.rtty_audio(rng, x.ita2_encode(text), snr, 0.4, 0.4))
        pn = 0.5 / 10 ** (0.0 / 10) * (x.RATE / 2) / 2500       # gap noise as at 0 dB
        parts.append((rng.standard_normal(int(a.gap * x.RATE)) * np.sqrt(pn)).astype(np.float32))
    audio = np.concatenate(parts)
    pcm = np.clip(np.rint(audio / np.abs(audio).max() * 0.7 * 32767), -32768, 32767).astype("<i2")
    with wave.open(a.out, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(x.RATE)
        w.writeframes(pcm.tobytes())
    print(f"{a.out}: {len(pcm) / x.RATE:.1f} s", file=sys.stderr)


if __name__ == "__main__":
    main()
