#!/bin/sh
# tools/deeprtty-ref/compare.sh PYTHON DEEPRTTY BUILDDIR [SEEDS]
#
# Holds IonoSpotter's DeepRTTY read-out (ionospotter-drtty-ref: e04's front
# end, our kernel, our port of the overlap merger and ITA2) to e04's own
# examples/python/rtty_stream.py (ONNX Runtime) on synthetic recordings:
# the same ITA2 codes, and the same text.
#
#   PYTHON    a Python with numpy and onnxruntime (a venv)
#   DEEPRTTY  a checkout of e04/DeepRTTY at 8374bf8 (model.onnx, model.onnx.json,
#             examples/python/rtty_stream.py)
#   BUILDDIR  the meson build with ionospotter-drtty-ref
#   SEEDS     the recordings' seeds (default "1 2 3")
#
# Not a meson gate: it needs ONNX Runtime and e04's checkout.
# Part of IonoSpotter. GPL-3.0-or-later.
set -eu
PY=$1; UP=$2; B=$3; SEEDS=${4:-"1 2 3"}
HERE=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
fail=0
for s in $SEEDS; do
  "$PY" -I -B "$HERE/make_wav.py" "$T/r$s.wav" --seed "$s"
  "$PY" -I -B -c 'import sys,wave; w=wave.open(sys.argv[1]); sys.stdout.buffer.write(w.readframes(w.getnframes()))' \
      "$T/r$s.wav" > "$T/r$s.s16"
  for mode in "" "--raw-codes"; do
    "$PY" -I -B "$UP/examples/python/rtty_stream.py" --model "$UP/model.onnx" \
        --metadata "$UP/model.onnx.json" $mode < "$T/r$s.s16" > "$T/up$s$mode.txt"
    "$B/ionospotter-drtty-ref" $mode "$T/r$s.wav" > "$T/our$s$mode.txt"
    if cmp -s "$T/up$s$mode.txt" "$T/our$s$mode.txt"; then
      echo "seed $s ${mode:-text}: same"
    else
      echo "seed $s ${mode:-text}: DIFFERENT"
      diff "$T/up$s$mode.txt" "$T/our$s$mode.txt" | head -6
      fail=1
    fi
  done
  echo "  reads: $(tr '\n\r' '  ' < "$T/our$s.txt")"
done
exit $fail
