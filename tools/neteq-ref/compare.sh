#!/bin/sh
# web/neteq/neteq.js against upstream NetEq, sample for sample and decision
# for decision:
#  1. the DSP parts on six signals (tests/neteq-twin.js vs ref.cc);
#  2. the controller (DecisionLogic + DelayManager) on three recorded runs
#     of the JS NetEq — every PacketArrived/GetDecision and the calls between
#     them replayed into upstream's (ctlrec.js vs ctl.cc).
# Prints the sha256 the gate (tests/neteq-js.js) keeps for 1.
# Usage: compare.sh WORKDIR   (build.sh's; built first if need be)
# Part of IonoSpotter. GPL-3.0-or-later.
set -e
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../.." && pwd)
WD=${1:?usage: compare.sh WORKDIR}
[ -x "$WD/ref" ] && [ -x "$WD/ctl" ] || "$HERE/build.sh" "$WD"
cd "$WD"
node -e "const t=require('$ROOT/tests/neteq-twin.js'); require('fs').writeFileSync('sig.bin', Buffer.from(t.signals().buffer))"
./ref sig.bin > ref.bin
node -e "
const t = require('$ROOT/tests/neteq-twin.js'), N = require('$ROOT/web/neteq/neteq.js'), fs = require('fs');
const ref = new Int16Array(new Uint8Array(fs.readFileSync('ref.bin')).buffer);
const got = t.dsp(N, new Int16Array(new Uint8Array(fs.readFileSync('sig.bin')).buffer));
let d = -1;
for (let i = 0; i < Math.max(ref.length, got.length); i++) if (ref[i] !== got[i]) { d = i; break; }
console.log('dsp: ' + ref.length + ' upstream values, ' + (d < 0 ? 'all equal' : 'FIRST DIFFERENCE at ' + d));
console.log('dsp sha256 (upstream): ' + require('crypto').createHash('sha256').update(fs.readFileSync('ref.bin')).digest('hex'));
if (d >= 0) process.exit(1);"
node "$HERE/ctlrec.js" "$ROOT/web/neteq/neteq.js" > /dev/null
bad=0
for c in lan:20 net:20 bad:0; do
  n=${c%%:*}; m=${c##*:}
  ./ctl "$m" 2000 < "ctl-$n.ev" > "ctl-$n.c.txt"
  k=$(diff "ctl-$n.js.txt" "ctl-$n.c.txt" | grep -c '^<' || true)
  echo "controller $n: $(wc -l < "ctl-$n.js.txt") answers, $k differ"
  [ "$k" = 0 ] || bad=1
done
exit $bad
