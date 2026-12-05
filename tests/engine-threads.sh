#!/usr/bin/env bash
# Gate engine-threads — a band's channels spread over helper threads
# ([decode] engine_threads, SkimPipelineConfig.threads) must not move the
# output by one byte: the same recording on 1 thread and on 4 (and 3, an
# uneven split), CW v4 and v3 phased (A+B, the combiner per channel) and
# DeepRTTY. Inputs live outside git: a phased pair recorded by ionospotter
# ([record], <name>.cf32 + <name>-b.cf32) in $SKIM_PHASE_DIR (default
# /var/tmp/skimmer-iq/phase-p0); without them the gate SKIPS (77).
#
#   engine-threads.sh <ionospotter-replay>
set -euo pipefail
REPLAY=$1
D=${SKIM_PHASE_DIR:-/var/tmp/skimmer-iq/phase-p0}
A=$D/hd-20m-20261126-192147Z.cf32
B=$D/hd-20m-20261126-192147Z-b.cf32
if [[ ! -f $A || ! -f $B || ! -f $A.meta ]]; then
  echo "engine-threads: SKIP — no phased pair in $D"
  exit 77
fi
OUT=$(mktemp -d "${TMPDIR:-/tmp}/skimmer-threads.XXXXXX")
trap 'rm -rf "$OUT"' EXIT
mkdir -p "$OUT/cfg/ionospotter"
[[ -f /var/tmp/skimmer-iq/golden/scp/master.scp ]] &&
  cp /var/tmp/skimmer-iq/golden/scp/master.scp "$OUT/cfg/ionospotter/"

# one job: <name> <threads> <env…>; the output with paths and wall time cut
job() {
  local name=$1 t=$2; shift 2
  local d=$OUT/$name-$t
  mkdir -p "$d"
  ln -s "$A" "$d/"
  grep -v '^pair_b:' "$A.meta" > "$d/$(basename "$A").meta"   # B only when asked
  env -i HOME="$OUT" PATH=/usr/bin:/bin XDG_CONFIG_HOME="$OUT/cfg" SKIM_DCW4_ISA=generic \
      SKIM_DRTTY_ISA=generic SKIM_ENGINE_THREADS=$t SKIM_REPLAY_FEED=new "$@" \
      "$REPLAY" "$d/$(basename "$A")" > "$d/out.raw" 2> "$d/err.txt"
  sed -e "s#$d/##g" -e 's/ in [0-9.]* s wall ([0-9.]*x)//' "$d/out.raw" > "$d/out.txt"
  mv "$d/$(basename "$A").decodes.log" "$d/decodes.log"
}

fail=0
check() {
  local name=$1; shift
  local pids=()
  for t in 1 3 4; do job "$name" $t "$@" & pids+=($!); done
  for p in "${pids[@]}"; do wait "$p" || { echo "FAIL $name: a replay failed"; fail=1; }; done
  for t in 3 4; do
    for f in out.txt err.txt decodes.log; do
      if ! cmp -s "$OUT/$name-1/$f" "$OUT/$name-$t/$f"; then
        echo "FAIL $name: $f on $t threads differs from 1"
        diff "$OUT/$name-1/$f" "$OUT/$name-$t/$f" | head -10
        fail=1
      fi
    done
  done
  local n
  n=$(wc -l < "$OUT/$name-1/decodes.log")
  [[ $n -gt 20 ]] || { echo "FAIL $name: only $n decode lines — nothing tested"; fail=1; }
  echo "ok   $name: 1 = 3 = 4 threads ($n decode lines)"
}

check v4-phased SKIM_CW_ENGINE=v4 SKIM_REPLAY_B="$B" SKIM_REPLAY_TO=90
check v3-phased SKIM_CW_ENGINE=v3 SKIM_REPLAY_B="$B" SKIM_REPLAY_TO=90
check v3-plain  SKIM_CW_ENGINE=v3 SKIM_REPLAY_TO=90
check deep-rtty SKIM_MODE=rtty SKIM_RTTY_ENGINE=deep SKIM_CW_ENGINE=v2 SKIM_REPLAY_B="$B" SKIM_REPLAY_TO=60
exit $fail
