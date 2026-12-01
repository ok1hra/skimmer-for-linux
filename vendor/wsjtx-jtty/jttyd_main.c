/* jttyd_main.c — ionospotter-jttyd: WSJT-X's JTTY receiver on a stream.
 *
 * Ours (not WSJT-X's): it drives the GUI's own receive path — the receive
 * context of lib/jtty/jtty_receive_context.f90 (jtty_rx_*, C entry points
 * upstream) — exactly as WSJT-X 3.3's stream session does
 * (lib/streaming_jtty.f90: begin, append, one decoder step at a time while a
 * search window is there, the updates after each step, the final window at
 * the end), without the rest of wsjt-codec (every other mode, the control
 * frames, the encoder).
 *
 *   ionospotter-jttyd [F0 FTOL [NFA NFB]]
 *
 * stdin: the audio, 16-bit little-endian mono at 12 kHz, as long as it
 * comes (a dial's USB audio, the dial at 0 Hz). F0 ± FTOL is the decoder's
 * own channel (default 1500 ± 300 Hz: the calling window), NFA … NFB the
 * range its two fixed 300 Hz channels (1350, 1650 Hz) are kept in (default
 * 200 … 2800). At the end of the input the last window is searched too and
 * every message in progress gets its terminal line.
 *
 * stdout, a line an update (flushed):
 *   U <id> <state> <freq> <snr> <start> <latest> <text>
 * id: the message (the same on each of its updates); state 0 growing,
 * 1 complete, 2 expired (no frame for ~8 s), 3 ended (the input ended);
 * freq: the latest frame's lowest tone, Hz; snr: the first frame's, dB;
 * start, latest: the first and latest frame's sync, s from the first
 * sample; text: as the GUI shows it (filler removed, ≤ 80 characters).
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* lib/jtty/jtty_receive_context.f90, lib/jtty/jtty_filler.f90 (bind(C)) */
extern int     jtty_rx_create(void);
extern void    jtty_rx_destroy(int handle);
extern void    jtty_rx_begin(int handle, int64_t session, int64_t origin, int64_t first, int nsps);
extern int64_t jtty_rx_next_search_sample(int handle);
extern int64_t jtty_rx_next_required_sample(int handle);
extern int     jtty_rx_process(int handle, const int16_t *pcm, int count, int64_t first, int64_t stop,
                               int max_steps, int nfa, int nfb, float f0, float ftol);
extern void    jtty_rx_end(int handle, int reason);
extern int     jtty_rx_take_updates(int handle, int capacity, char *text, int64_t *ids, float *freqs,
                                    double *starts, double *latest, int *terminals, int *snrs);
extern int     jtty_strip_filler_text(const char *text, int length, char *stripped);
/* lib/jtty/jtty_receive_context.f90 has a Fortran-only final step; its C
 * twin is the same call with the window past the end searched: we zero-pad
 * one window instead (as if silence followed), which is what it does. */

enum { NSPS = 384, NFRAME = 59 * NSPS, WINDOW = NFRAME + NFRAME / 4, CAP = 30, ENDED = 3 };

static int16_t *pcm;
static size_t   pcm_size, pcm_count;
static int64_t  pcm_base;

static void emit(int h) {
  char text[80 * CAP], line[81], shown[81];
  int64_t ids[CAP];
  float freqs[CAP];
  double starts[CAP], latest[CAP];
  int term[CAP], snrs[CAP];
  for (;;) {
    const int n = jtty_rx_take_updates(h, CAP, text, ids, freqs, starts, latest, term, snrs);
    for (int i = 0; i < n; i++) {
      memcpy(line, text + 80 * i, 80);
      int len = 80;
      while (len > 0 && (line[len - 1] == ' ' || line[len - 1] == 0)) { len--; }
      const int m = len ? jtty_strip_filler_text(line, len, shown) : 0;
      shown[m < 0 ? 0 : m > 80 ? 80 : m] = 0;
      for (char *c = shown; *c; c++) { if ((unsigned char)*c < 0x20) { *c = ' '; } }
      printf("U %lld %d %.3f %d %.6f %.6f %s\n", (long long)ids[i], term[i], (double)freqs[i], snrs[i],
             starts[i], latest[i], shown);
    }
    fflush(stdout);
    if (n < CAP) { return; }
  }
}

static void append(const int16_t *s, size_t n, int h) {
  if (pcm_count + n > pcm_size) {
    int64_t drop = jtty_rx_next_required_sample(h) - pcm_base;
    if (drop < 0) { drop = 0; }
    if ((size_t)drop > pcm_count) { drop = (int64_t)pcm_count; }
    if (drop > 0) {
      memmove(pcm, pcm + drop, (pcm_count - (size_t)drop) * sizeof *pcm);
      pcm_count -= (size_t)drop;
      pcm_base += drop;
    }
    if (pcm_count + n > pcm_size) {
      size_t want = pcm_size * 2 > pcm_count + n ? pcm_size * 2 : pcm_count + n;
      int16_t *g = realloc(pcm, want * sizeof *pcm);
      if (!g) { fprintf(stderr, "ionospotter-jttyd: out of memory\n"); exit(1); }
      pcm = g;
      pcm_size = want;
    }
  }
  memcpy(pcm + pcm_count, s, n * sizeof *s);
  pcm_count += n;
}

/* as the GUI does: a decoder step while a search window is there */
static void decode(int h, int nfa, int nfb, float f0, float ftol) {
  for (;;) {
    const int64_t end = pcm_base + (int64_t)pcm_count;
    if (jtty_rx_next_search_sample(h) + WINDOW > end) { return; }
    const int64_t req = jtty_rx_next_required_sample(h);
    if (req < pcm_base) { fprintf(stderr, "ionospotter-jttyd: the audio needed is gone\n"); exit(1); }
    const size_t first = (size_t)(req - pcm_base);
    const int done = jtty_rx_process(h, pcm + first, (int)(pcm_count - first), req, end, 1, nfa, nfb, f0, ftol);
    emit(h);
    if (done < 0) { fprintf(stderr, "ionospotter-jttyd: the decoder refused the audio (%d)\n", done); exit(1); }
    if (done == 0) { return; }
  }
}

int main(int argc, char **argv) {
  const float f0 = argc > 2 ? (float)atof(argv[1]) : 1500.0f;
  const float ftol = argc > 2 ? (float)atof(argv[2]) : 300.0f;
  const int nfa = argc > 4 ? atoi(argv[3]) : 200, nfb = argc > 4 ? atoi(argv[4]) : 2800;
  if (f0 < 0 || f0 > 6000 || ftol < 0 || ftol > 6000 || nfa < 0 || nfa > 6000 || nfb < 0 || nfb > 6000) {
    fprintf(stderr, "usage: ionospotter-jttyd [F0 FTOL [NFA NFB]]  (Hz, 0 to 6000; 16-bit 12 kHz audio on stdin)\n");
    return 2;
  }
  const int h = jtty_rx_create();
  if (!h) { fprintf(stderr, "ionospotter-jttyd: no receive context\n"); return 1; }
  pcm_size = 1u << 17;
  pcm = malloc(pcm_size * sizeof *pcm);
  jtty_rx_begin(h, 1, 0, 0, NSPS);
  int16_t buf[4096];
  uint8_t odd = 0;
  int have_odd = 0;
  for (;;) {
    uint8_t raw[sizeof buf + 1];
    size_t off = 0;
    if (have_odd) { raw[0] = odd; off = 1; have_odd = 0; }
    const ssize_t r = read(0, raw + off, sizeof buf);
    if (r < 0 && errno == EINTR) { continue; }
    if (r <= 0) { break; }
    size_t n = off + (size_t)r;
    if (n & 1) { odd = raw[n - 1]; have_odd = 1; n--; }
    for (size_t i = 0; i < n / 2; i++) { buf[i] = (int16_t)(raw[2 * i] | (raw[2 * i + 1] << 8)); }
    append(buf, n / 2, h);
    decode(h, nfa, nfb, f0, ftol);
  }
  /* the end: silence for one more window, so a last frame still decodes */
  static const int16_t zero[WINDOW];
  append(zero, WINDOW, h);
  decode(h, nfa, nfb, f0, ftol);
  jtty_rx_end(h, ENDED);
  emit(h);
  jtty_rx_destroy(h);
  free(pcm);
  return 0;
}
