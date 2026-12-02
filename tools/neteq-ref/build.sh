#!/bin/sh
# Builds upstream NetEq's DSP parts and controller (the pinned WebRTC commit,
# a sparse checkout — nothing of it goes into this tree) with the stub
# headers beside this script, into two programs: ref (ref.cc) and ctl
# (ctl.cc). Usage: build.sh WORKDIR   (WORKDIR gets webrtc/, obj/ and the programs)
# Part of IonoSpotter. GPL-3.0-or-later.
set -e
PIN=5c2114e251ee274c81be973d6fb09032e9cb83b4     # = web/neteq/VENDOR.md
HERE=$(cd "$(dirname "$0")" && pwd)
WD=${1:?usage: build.sh WORKDIR}
mkdir -p "$WD"; cd "$WD"
if [ ! -d webrtc/.git ]; then
  git init -q webrtc
  git -C webrtc remote add origin https://webrtc.googlesource.com/src
  git -C webrtc sparse-checkout set --no-cone /modules/audio_coding/neteq/ /common_audio/signal_processing/ \
    /common_audio/third_party/spl_sqrt_floor/ /api/neteq/ /api/numerics/ /rtc_base/numerics/ /LICENSE /PATENTS
  git -C webrtc fetch -q --depth 1 --filter=blob:none origin "$PIN"
  git -C webrtc checkout -q FETCH_HEAD
fi
test "$(git -C webrtc rev-parse HEAD)" = "$PIN" || { echo "webrtc/ is not at $PIN" >&2; exit 1; }
W=$WD/webrtc; N=$W/modules/audio_coding/neteq; P=$W/common_audio/signal_processing
mkdir -p obj
cxx() { g++ -std=c++20 -O1 -w -I "$HERE/stub" -I "$W" -c "$1" -o "obj/$2.o"; }
cc() { gcc -O1 -w -include stddef.h -I "$HERE/stub" -I "$W" -c "$1" -o "obj/$2.o"; }
for f in sync_buffer audio_multi_vector audio_vector background_noise random_vector expand merge normal \
         accelerate preemptive_expand time_stretch dsp_helper cross_correlation; do cxx "$N/$f.cc" "n_$f"; done
cxx "$P/dot_product_with_scale.cc" spl_dot
for f in cross_correlation downsample_fast min_max_operations levinson_durbin filter_ar_fast_q12 filter_ma_fast_q12 \
         vector_scaling_operations division_operations spl_inl vector_operations copy_set_operations spl_init; do
  cc "$P/$f.c" "spl_$f"
done
cc "$W/common_audio/third_party/spl_sqrt_floor/spl_sqrt_floor.c" spl_sqrt_floor
cxx "$HERE/ref.cc" ref
g++ -o ref obj/ref.o obj/n_*.o obj/spl_*.o
for f in decision_logic delay_manager underrun_optimizer reorder_optimizer histogram packet_arrival_history \
         buffer_level_filter delay_constraints; do cxx "$N/$f.cc" "c_$f"; done
cxx "$W/api/neteq/tick_timer.cc" c_tick_timer
cxx "$HERE/ctl.cc" ctl
g++ -o ctl obj/ctl.o obj/c_*.o
echo "built $WD/ref and $WD/ctl at $PIN"
