#!/bin/bash
# What two antennas give, counted in calls (docs/PHASING.md, "The standing
# bench"): every recorded pair of a directory ([record] of a phased band:
# X.cf32 + X-b.cf32) replayed as antenna A alone, antenna B alone and
# phased in each mode, through the whole CW pipeline — and, where the pair
# holds an FT8 dial, the band's own IQ (A, B, the band-level combination)
# through the FT8 decoder. The answer to "does phasing help here, or should
# the band run on one antenna" that no SNR meter gives: the calls each way
# finds.
#
#   tools/phase-calls-bench.sh BUILDDIR PAIRDIR [OUTDIR]
#
#   ENGINES="v4 v3"            the CW engines to run (default: v4)
#   MODES="a b mrc mvdr auto"  A alone, B alone, the phased modes
#   JOBS=8                     replays side by side
#   FT8=1                      the FT8 part too (needs ionospotter-ft8-replay)
#   DIGI="window merged"       … and [phase] digital's two other ways, on the
#                              pair as the product runs it (ionospotter-ft8-replay
#                              --b): the combination on the antenna its own
#                              window hears better, and each antenna decoded
#                              beside it with the messages merged
#   DIGI_PHASE=auto            the mode they run in
#
# The fixtures are not touched: each run works on links in its own
# directory under OUTDIR (default: a new one under $TMPDIR), where every
# replay's output stays — but for the band's IQ of a phased run (as large
# as the recording), which is removed as soon as its FT8 run is done; JOBS
# of them may exist at once. A call counts when it is in the replay's station
# table (the extractor named it and the table kept it); "fed" = it also
# went out on the feed under the default policy. A call only one way found
# may be that way's bust — the table at the end lists them.
set -u
B=${1:?usage: phase-calls-bench.sh BUILDDIR PAIRDIR [OUTDIR]}
D=${2:?usage: phase-calls-bench.sh BUILDDIR PAIRDIR [OUTDIR]}
OUT=${3:-$(mktemp -d "${TMPDIR:-/tmp}/phase-calls.XXXXXX")}
ENGINES=${ENGINES:-v4}
MODES=${MODES:-a b mrc mvdr auto}
JOBS=${JOBS:-8}
FT8=${FT8:-1}
DIGI=${DIGI-window merged}
DIGI_PHASE=${DIGI_PHASE:-auto}
B=$(cd "$B" && pwd)
D=$(cd "$D" && pwd)
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)

pairs=()
for a in "$D"/*.cf32; do
  case $a in *-b.cf32) continue ;; esac
  [ -f "${a%.cf32}-b.cf32" ] && [ -f "$a.meta" ] && pairs+=("$a")
done
[ ${#pairs[@]} -gt 0 ] || { echo "no pairs (X.cf32 + X-b.cf32 + X.cf32.meta) in $D" >&2; exit 2; }

# one replay: the pair linked into its own directory, the mode by env
run_cw() {       # A-file engine mode
  local a=$1 eng=$2 mode=$3 base w
  base=$(basename "${a%.cf32}")
  w="$OUT/$base.$eng.$mode"
  mkdir -p "$w"
  ln -sf "$a" "$w/a.cf32"
  ln -sf "${a%.cf32}-b.cf32" "$w/a-b.cf32"
  sed -e 's/^pair_b:.*/pair_b: a-b.cf32/' "$a.meta" > "$w/a.cf32.meta"
  local extra=()
  [ "$FT8" = 1 ] && [ "$mode" != a ] && [ "$mode" != b ] && extra=(SKIM_REPLAY_BAND_OUT="$w/band.cf32")
  ( cd "$w" && env SKIM_CW_ENGINE="$eng" SKIM_REPLAY_PHASE="$mode" SKIM_REPLAY_FEED=new "${extra[@]}" \
      "$B/ionospotter-replay" a.cf32 > out.txt 2> err.txt )
  # the station table: between its head and the summary
  awk '/^call +kHz/ { on = 1; next } /^$/ { on = 0 } on { print $1 }' "$w/out.txt" | sort -u > "$w/calls"
  grep '^feed:' "$w/err.txt" | awk '{ print $2 }' | sort -u > "$w/fed"
  # the first engine's band IQ through FT8 at once, then it goes
  if [ -f "$w/band.cf32" ]; then
    [ "$eng" = "${ENGINES%% *}" ] && [ -x "$B/ionospotter-ft8-replay" ] && run_ft8 "$a" "$mode" "$eng"
    rm -f -- "$w/band.cf32"
  fi
}

run_ft8() {      # A-file what (a | b | <mode>) engine
  local a=$1 what=$2 eng=$3 base w f
  base=$(basename "${a%.cf32}")
  w="$OUT/$base.ft8.$what"
  mkdir -p "$w"
  case $what in
    a) ln -sf "$a" "$w/x.cf32"; cp "$a.meta" "$w/x.cf32.meta" ;;
    b) ln -sf "${a%.cf32}-b.cf32" "$w/x.cf32"; cp "${a%.cf32}-b.cf32.meta" "$w/x.cf32.meta" 2>/dev/null || cp "$a.meta" "$w/x.cf32.meta" ;;
    *) f="$OUT/$base.$eng.$what/band.cf32"
       [ -s "$f" ] || return 0
       ln -sf "$f" "$w/x.cf32"; cp "$f.meta" "$w/x.cf32.meta" ;;
  esac
  ( cd "$w" && "$B/ionospotter-ft8-replay" x.cf32 > out.txt 2> err.txt )
  # every sender the decoder named, once (the replay's SPOT lines), and
  # every message it decoded (DEC)
  grep '^SPOT ' "$w/out.txt" | awk '{ print $2 }' | sort -u > "$w/calls"
  grep '^DEC ' "$w/out.txt" > "$w/fed"
}

# the pair as the product runs FT8/FT4 on both antennas ([phase] digital)
run_digi() {     # A-file way (window | merged)
  local a=$1 way=$2 base w
  base=$(basename "${a%.cf32}")
  w="$OUT/$base.ft8.$way"
  mkdir -p "$w"
  ln -sf "$a" "$w/a.cf32"
  ln -sf "${a%.cf32}-b.cf32" "$w/a-b.cf32"
  cp "$a.meta" "$w/a.cf32.meta"
  ( cd "$w" && "$B/ionospotter-ft8-replay" a.cf32 --b a-b.cf32 --phase "$DIGI_PHASE" --digital "$way" \
      > out.txt 2> err.txt )
  grep '^SPOT ' "$w/out.txt" | awk '{ print $2 }' | sort -u > "$w/calls"
  grep '^DEC ' "$w/out.txt" > "$w/fed"
}

wait_slot() { while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do wait -n; done; }

echo "phase-calls-bench: ${#pairs[@]} pairs of $D, engines $ENGINES, modes $MODES → $OUT"
for a in "${pairs[@]}"; do
  for eng in $ENGINES; do
    for mode in $MODES; do
      wait_slot
      run_cw "$a" "$eng" "$mode" &
    done
  done
done
wait

if [ "$FT8" = 1 ] && [ -x "$B/ionospotter-ft8-replay" ]; then
  eng1=${ENGINES%% *}
  for a in "${pairs[@]}"; do
    for what in $MODES; do
      case $what in a|b) wait_slot; run_ft8 "$a" "$what" "$eng1" & ;; esac
    done
    for way in $DIGI; do
      wait_slot
      run_digi "$a" "$way" &
    done
  done
  wait
fi

# ---- the report -------------------------------------------------------------------
count() { [ -f "$1" ] && wc -l < "$1" || echo 0; }
report() {       # tag (engine, or "ft8") file (calls | fed) title [columns]
  local tag=$1 file=$2 title=$3 cols=${4:-$MODES} m a base
  echo
  echo "== $title"
  printf '%-34s' "pair"
  for m in $cols; do printf '%7s' "$m"; done
  echo
  for a in "${pairs[@]}"; do
    base=$(basename "${a%.cf32}")
    printf '%-34s' "$base"
    for m in $cols; do printf '%7s' "$(count "$OUT/$base.$tag.$m/$file")"; done
    echo
  done
  printf '%-34s' "all pairs (a call once a pair)"
  for m in $cols; do
    local t=0
    for a in "${pairs[@]}"; do
      base=$(basename "${a%.cf32}")
      t=$((t + $(count "$OUT/$base.$tag.$m/$file")))
    done
    printf '%7s' "$t"
  done
  echo
}
single() {       # tag: calls only one way found, and what a phased mode lost
  local tag=$1 m a base
  echo
  echo "-- $tag: calls the better single antenna found and a mode did not (lost), and the reverse (won)"
  for m in $MODES; do
    case $m in a|b) continue ;; esac
    local lost=0 won=0
    for a in "${pairs[@]}"; do
      base=$(basename "${a%.cf32}")
      local ab="$OUT/$base.$tag.ab"
      sort -u "$OUT/$base.$tag.a/calls" "$OUT/$base.$tag.b/calls" 2>/dev/null > "$ab"
      [ -f "$OUT/$base.$tag.$m/calls" ] || continue
      lost=$((lost + $(comm -23 "$ab" "$OUT/$base.$tag.$m/calls" | wc -l)))
      won=$((won + $(comm -13 "$ab" "$OUT/$base.$tag.$m/calls" | wc -l)))
    done
    printf '   %-6s lost %3d (of A ∪ B)   won %3d (neither A nor B alone)\n' "$m" "$lost" "$won"
  done
}

for eng in $ENGINES; do
  report "$eng" calls "CW $eng: calls in the station table"
  report "$eng" fed "CW $eng: calls that went out on the feed"
  single "$eng"
  echo
  echo "-- CW $eng: measured by the combiner over each run (the phased modes)"
  for a in "${pairs[@]}"; do
    base=$(basename "${a%.cf32}")
    for m in $MODES; do
      case $m in a|b) continue ;; esac
      printf '   %-30s %-5s %s\n' "$base" "$m" \
        "$(grep '^phasing measured' "$OUT/$base.$eng.$m/out.txt" | sed -e 's/^phasing measured ([^)]*): //' | cut -c1-150)"
    done
  done
done
if [ "$FT8" = 1 ] && [ -x "$B/ionospotter-ft8-replay" ]; then
  report ft8 calls "FT8 / FT4: senders decoded from the band's own IQ" "$MODES $DIGI"
  report ft8 fed "FT8 / FT4: messages decoded" "$MODES $DIGI"
  single ft8
  if [ -n "$DIGI" ]; then
    echo
    echo "-- window, merged: [phase] digital in mode $DIGI_PHASE — the combination on the antenna the FT8/FT4 window"
    echo "   itself hears better; each antenna decoded beside the combination, a message once. What the windows decided:"
    for a in "${pairs[@]}"; do
      base=$(basename "${a%.cf32}")
      for way in $DIGI; do
        [ -f "$OUT/$base.ft8.$way/out.txt" ] || continue
        grep '^# window' "$OUT/$base.ft8.$way/out.txt" | sed -e "s/^# /   $(printf '%-30s' "$base") /"
        break
      done
    done
  fi
fi
echo
echo "every replay's output: $OUT"
