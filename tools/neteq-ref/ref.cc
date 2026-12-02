// Upstream NetEq DSP modules on signals from a file; every output to stdout (int16 LE).
#include <cstdio>
#include <cstdint>
#include <vector>
#include "modules/audio_coding/neteq/sync_buffer.h"
#include "modules/audio_coding/neteq/background_noise.h"
#include "modules/audio_coding/neteq/random_vector.h"
#include "modules/audio_coding/neteq/expand.h"
#include "modules/audio_coding/neteq/merge.h"
#include "modules/audio_coding/neteq/normal.h"
#include "modules/audio_coding/neteq/accelerate.h"
#include "modules/audio_coding/neteq/preemptive_expand.h"
#include "modules/audio_coding/neteq/statistics_calculator.h"
#include "modules/audio_coding/neteq/decoder_database.h"
using namespace webrtc;
static std::vector<int16_t> sig;
static size_t pos = 0;
static void out(const int16_t* p, size_t n) { fwrite(p, 2, n, stdout); }
static void outi(int32_t x);
static void outv(const AudioMultiVector& v) { outi((int32_t)v.Size()); std::vector<int16_t> t(v.Size()); v[0].CopyTo(v.Size(), 0, t.data()); out(t.data(), t.size()); }
static void outi(int32_t x) { int16_t a[2] = {(int16_t)(x & 0xffff), (int16_t)(x >> 16)}; out(a, 2); }
// what GetAudio does after each push: read 10 ms if there is that much, keep the overlap
static void consume(SyncBuffer& sb) { if (sb.FutureLength() >= 80 + 5) sb.set_next_index(sb.next_index() + 80); if (sb.FutureLength() < 5) sb.set_next_index(sb.next_index() - (5 - sb.FutureLength())); }
static const int16_t* take(size_t n) { const int16_t* p = &sig[pos]; pos += n; return p; }
int main(int argc, char** argv) {
  FILE* f = fopen(argv[1], "rb"); int16_t s; while (fread(&s, 2, 1, f) == 1) sig.push_back(s); fclose(f);
  const int nsig = 6, per = (int)(sig.size() / nsig);
  for (int k = 0; k < nsig; k++) {
    pos = (size_t)k * per;
    StatisticsCalculator stats; DecoderDatabase db;
    SyncBuffer sb(1, 8640);
    BackgroundNoise bgn(1);
    RandomVector rv;
    Expand expand(&bgn, &sb, &rv, &stats, 8000, 1);
    Merge merge(8000, 1, &expand, &sb);
    Normal normal(8000, &db, bgn, &expand, &stats);
    Accelerate acc(8000, 1, bgn);
    PreemptiveExpand pe(8000, 1, bgn, 5);
    sb.set_next_index(sb.next_index() - expand.overlap_length());
    // history: 40 frames of 10 ms, the noise estimate after each
    for (int i = 0; i < 40; i++) {
      AudioMultiVector v(1); v.PushBackInterleaved(std::span<const int16_t>(take(80), 80));
      sb.PushBack(v); consume(sb);
      outi(bgn.Update(sb)); outi(bgn.Energy(0));
    }
    // 7 expands
    for (int i = 0; i < 7; i++) {
      AudioMultiVector v(1); expand.Process(&v); outv(v); sb.PushBack(v); consume(sb); outi(expand.MuteFactor(0));
    }
    // merge 160 new samples
    { const int16_t* ip = take(160); std::vector<int16_t> in(ip, ip + 160); AudioMultiVector o(1);
      size_t n = merge.Process(in.data(), in.size(), &o); outi((int32_t)n); outv(o); sb.PushBack(o); consume(sb); expand.Reset(); }
    // 3 expands, then normal after expand
    for (int i = 0; i < 3; i++) { AudioMultiVector v(1); expand.Process(&v); outv(v); sb.PushBack(v); consume(sb); }
    { AudioMultiVector o(1); normal.Process(take(80), 80, NetEq::Mode::kExpand, &o); outv(o); sb.PushBack(o); consume(sb); }
    // accelerate (normal, fast) and preemptive expand (old data 0, 40, 120, 200) on 240-sample inputs
    for (int fast = 0; fast < 2; fast++) {
      AudioMultiVector o(1); size_t ch = 0;
      int rc = acc.Process(take(240), 240, fast, &o, &ch); outi(rc); outi((int32_t)ch); outv(o);
    }
    for (int old : {0, 40, 120, 200}) {
      AudioMultiVector o(1); size_t ch = 0;
      int rc = pe.Process(take(240), 240, old, &o, &ch); outi(rc); outi((int32_t)ch); outv(o);
    }
    // the sync buffer at the end
    outv(sb);
  }
  return 0;
}
