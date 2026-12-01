/*
 * ionospotter-cw-bench — run the CW backend alone on recorded channels.
 *
 *   ionospotter-cw-bench FILE...
 *
 * Each FILE is one channelizer channel as cf32 (interleaved float I/Q at
 * the CW channel rate, 250 Hz) — what ionospotter-replay writes with
 * SKIM_DUMP_CHAN + SKIM_DUMP_DIR. Every file gets a fresh decoder; the
 * output is "== FILE" and then one "<stream s> |text|" line per decode.
 * The decoder's own SKIM_V2_* / SKIM_CW_V1 switches apply, so a change to
 * the decoder is screened in seconds against real channels
 * (skimmer-compare/cqww/corpus.py bench) before a full replay confirms it.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>

#include "engine/decode_cw.h"

#define RATE 250.0
#define BLK  64                           /* max frames per process() call  */

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: ionospotter-cw-bench FILE.cf32...\n");
    return 2;
  }
  /* SKIM_CW_ENGINE=v1|v2|v3 (SKIM_CW_V1=1 still means v1); v3 is the default. */
  const char *eng = g_getenv("SKIM_CW_ENGINE");
  const SkimDecodeBackend *b =
      (eng && g_ascii_strcasecmp(eng, "v1") == 0) || (!eng && g_getenv("SKIM_CW_V1"))
          ? skim_decode_cw()
      : eng && g_ascii_strcasecmp(eng, "v2") == 0 ? skim_decode_cw_v2()
                                                   : skim_decode_cw_v3();
  static float buf[2 * BLK];
  /* SKIM_BENCH_BLK: frames per process() call — a replay at 192 kHz hands
   * each channel 2-3 frames per call, not 64. */
  const char *be = g_getenv("SKIM_BENCH_BLK");
  const guint blk = be && be[0] ? CLAMP((guint)atoi(be), 1u, (guint)BLK) : BLK;
  for (int i = 1; i < argc; i++) {
    FILE *f = fopen(argv[i], "rb");
    if (!f) {
      fprintf(stderr, "cannot open %s\n", argv[i]);
      continue;
    }
    gpointer st = b->channel_new(RATE);
    guint64 n = 0;
    size_t k;
    printf("== %s\n", argv[i]);
    while ((k = fread(buf, 2 * sizeof(float), blk, f)) > 0) {
      SkimDecode d;
      if (b->process(st, buf, (guint)k, &d)) {
        printf("%.2f |%s|\n", (double)n / RATE, d.text);
      }
      n += k;
    }
    b->channel_free(st);
    fclose(f);
  }
  return 0;
}
