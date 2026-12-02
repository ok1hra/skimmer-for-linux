// Replays recorded controller calls into upstream's DecisionLogic + DelayManager.
#include <cstdio>
#include <cstring>
#include <memory>
#include "api/field_trials_view.h"
#include "api/neteq/tick_timer.h"
#include "modules/audio_coding/neteq/decision_logic.h"
#include "modules/audio_coding/neteq/delay_manager.h"
#include "modules/audio_coding/neteq/buffer_level_filter.h"
using namespace webrtc;
int main(int argc, char** argv) {
  int base_min = atoi(argv[1]), max_delay = atoi(argv[2]);
  TickTimer tt(10);
  FieldTrialsView ft;
  NetEqController::Config cfg{true, false, 200, base_min, &tt};
  DecisionLogic dl(cfg, std::make_unique<DelayManager>(DelayManager::Config(ft), &tt), std::make_unique<BufferLevelFilter>());
  dl.SetMaximumDelay(max_delay);
  dl.SetSampleRate(8000, 80);
  char op;
  while (scanf(" %c", &op) == 1) {
    if (op == 'T') { unsigned long long t; scanf("%llu", &t); while (tt.ticks() < t) tt.Increment(); }
    else if (op == 'A') {
      unsigned ts; int len, flush, upd; scanf("%u %d %d %d", &ts, &len, &flush, &upd);
      NetEqController::PacketArrivedInfo info{}; info.packet_length_samples = len; info.main_timestamp = ts; info.buffer_flush = flush;
      auto d = dl.PacketArrived(8000, upd, info);
      printf("A %d\n", d ? *d : -1);
    } else if (op == 'D') {
      long span, wait, mute, mode, gen, sbs, next; unsigned target;
      scanf("%ld %ld %u %ld %ld %ld %ld %ld", &span, &wait, &target, &mute, &mode, &gen, &sbs, &next);
      NetEqController::NetEqStatus st{};
      st.packet_buffer_info.span_samples = span; st.packet_buffer_info.span_samples_wait_time = wait;
      st.target_timestamp = target; st.expand_mutefactor = (int16_t)mute; st.last_mode = (NetEq::Mode)mode;
      st.generated_noise_samples = gen; st.sync_buffer_samples = sbs;
      if (next >= 0) st.next_packet = NetEqController::PacketInfo{(uint32_t)next, false, false};
      bool reset = false;
      int o = (int)dl.GetDecision(st, &reset);
      printf("D %d %d %d\n", o, dl.TargetLevelMs(), dl.GetFilteredBufferLevel());
    } else if (op == 'M') { int v; scanf("%d", &v); dl.AddSampleMemory(v); }
    else if (op == 'S') { int v; scanf("%d", &v); dl.set_sample_memory(v); }
    else if (op == 'P') { int v; scanf("%d", &v); dl.set_prev_time_scale(v); }
    else if (op == 'R') dl.SoftReset();
  }
  return 0;
}
