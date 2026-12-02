/* drtty_ref_main.c — ionospotter-drtty-ref [--raw-codes] [--no-usos] FILE:
 * e04's rtty_stream.py on IonoSpotter's code. FILE is mono 3200 S/s audio
 * with the pair centred at 800 Hz: a 16-bit PCM WAV, or raw s16le (as
 * `ffmpeg -ac 1 -ar 3200 -f s16le` gives), "-" = stdin. Windows of 12 s
 * every 7.995 s (8 s on the 48-sample grid), e04's front end on each
 * (drtty_front.c skim_drtty_spectrogram_ref), the normalisation and the
 * network (drtty_kernel.c), greedy tokens and the overlap merger
 * (drtty_merge.c), the tail window as StreamingDecoder.flush, one ITA2
 * decoder; prints the text (or the codes) as rtty_stream.py does.
 *
 * tools/deeprtty-ref/compare.sh holds it to rtty_stream.py itself.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "engine/drtty_front.h"
#include "engine/drtty_kernel.h"
#include "engine/drtty_merge.h"

#include <gio/gio.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define RATE    SKIM_DRTTY_RATE
#define WINDOW  (12 * RATE)                                   /* 38400 */
#define OUT_HOP SKIM_DRTTY_OUT_HOP

typedef struct {
  const SkimDrttyNet *net;
  SkimDrttyMerge     *merge;
  GArray             *tok, *done;
  guint32             windows;
} Run;

static void run_window(Run *r, gint64 start, const float *audio) {
  const guint T = 1 + WINDOW / SKIM_DRTTY_HOP;
  float *tile = g_new(float, (gsize)T * SKIM_DRTTY_BINS);
  const guint got = skim_drtty_spectrogram_ref(audio, WINDOW, tile);
  g_assert(got == T);
  skim_drtty_normalize(tile, T);
  const guint T1 = skim_drtty_output_frames(T);
  float *lp = g_new(float, (gsize)T1 * SKIM_DRTTY_CLASSES);
  skim_drtty_net_run(r->net, tile, T, lp, SKIM_DCW4_ISA_AUTO);
  g_array_set_size(r->tok, 0);
  skim_drtty_tokens(lp, T1, start, r->windows++, r->tok);
  skim_drtty_merge_push(r->merge, start, WINDOW, (const SkimDrttyToken *)r->tok->data, r->tok->len,
                        r->done);
  g_free(lp);
  g_free(tile);
}

/* 16-bit samples of a WAV's data chunk, or of raw s16le */
static float *read_audio(const char *path, gsize *n) {
  gchar *buf = NULL;
  gsize len = 0;
  GError *e = NULL;
  if (strcmp(path, "-") == 0) {
    GByteArray *b = g_byte_array_new();
    guint8 chunk[65536];
    size_t k;
    while ((k = fread(chunk, 1, sizeof chunk, stdin)) > 0) { g_byte_array_append(b, chunk, (guint)k); }
    len = b->len;
    buf = (gchar *)g_byte_array_free(b, FALSE);
  } else if (!g_file_get_contents(path, &buf, &len, &e)) {
    fprintf(stderr, "%s\n", e->message);
    return NULL;
  }
  const guint8 *p = (const guint8 *)buf, *data = p;
  gsize dlen = len;
  if (len >= 12 && memcmp(p, "RIFF", 4) == 0 && memcmp(p + 8, "WAVE", 4) == 0) {
    gsize at = 12;
    data = NULL;
    while (at + 8 <= len) {
      const guint32 cl = p[at + 4] | p[at + 5] << 8 | p[at + 6] << 16 | (guint32)p[at + 7] << 24;
      if (memcmp(p + at, "fmt ", 4) == 0 && at + 24 <= len) {
        const guint ch = p[at + 10] | p[at + 11] << 8;
        const guint32 sr = p[at + 12] | p[at + 13] << 8 | p[at + 14] << 16 | (guint32)p[at + 15] << 24;
        const guint bits = p[at + 22] | p[at + 23] << 8;
        if (ch != 1 || sr != RATE || bits != 16) {
          fprintf(stderr, "%s: %u ch, %u S/s, %u bit — need mono 3200 S/s 16-bit\n", path, ch, sr, bits);
          g_free(buf);
          return NULL;
        }
      } else if (memcmp(p + at, "data", 4) == 0) {
        data = p + at + 8;
        dlen = MIN((gsize)cl, len - at - 8);
        break;
      }
      at += 8 + cl + (cl & 1);
    }
    if (!data) {
      fprintf(stderr, "%s: no data chunk\n", path);
      g_free(buf);
      return NULL;
    }
  }
  *n = dlen / 2;
  float *a = g_new(float, MAX(*n, (gsize)1));
  for (gsize i = 0; i < *n; i++) {
    a[i] = (float)(gint16)(data[2 * i] | data[2 * i + 1] << 8) / 32768.0f;
  }
  g_free(buf);
  return a;
}

int main(int argc, char **argv) {
  gboolean raw = FALSE, no_usos = FALSE;
  GOptionEntry opts[] = {
    { "raw-codes", 0, 0, G_OPTION_ARG_NONE, &raw, "print the ITA2 codes, not text", NULL },
    { "no-usos", 0, 0, G_OPTION_ARG_NONE, &no_usos, "no unshift to letters after a space", NULL },
    { NULL, 0, 0, 0, NULL, NULL, NULL },
  };
  GOptionContext *ctx = g_option_context_new("FILE — e04's rtty_stream.py on IonoSpotter's code");
  g_option_context_add_main_entries(ctx, opts, NULL);
  GError *err = NULL;
  if (!g_option_context_parse(ctx, &argc, &argv, &err) || argc != 2) {
    fprintf(stderr, "%s\n", err ? err->message : "usage: ionospotter-drtty-ref [--raw-codes] FILE");
    return 2;
  }
  g_option_context_free(ctx);
  gsize n = 0;
  float *audio = read_audio(argv[1], &n);
  if (!audio) { return 1; }
  const char *nerr = NULL;
  Run r = { skim_drtty_net_shared(&nerr), NULL, NULL, NULL, 0 };
  if (!r.net) {
    fprintf(stderr, "the network: %s\n", nerr);
    return 1;
  }
  /* StreamConfig(): hop 8 s on the output grid, edge guard 0.5 s, the
   * tolerance 0.45 of a character (1 + 5 + 1.5 bits at 45.45 Bd) */
  const gint64 hop = MAX((gint64)OUT_HOP, (gint64)llround(8.0 * RATE / OUT_HOP) * OUT_HOP);
  const gint64 edge = (gint64)llround(0.5 * RATE);
  const double tol = 0.45 * (7.5 / 45.45 * RATE);
  r.merge = skim_drtty_merge_new(edge, tol);
  r.tok = g_array_new(FALSE, FALSE, sizeof(SkimDrttyToken));
  r.done = g_array_new(FALSE, FALSE, sizeof(SkimDrttyToken));

  gint64 next = 0, last_end = 0;
  while (next + WINDOW <= (gint64)n) {
    run_window(&r, next, audio + next);
    last_end = next + WINDOW;
    next += hop;
  }
  /* flush: one more window over the tail, mirror-padded when short */
  const gint64 total = (gint64)n;
  if (total && (total > last_end || last_end == 0)) {
    const gint64 start = MAX((gint64)0, total - WINDOW);
    float *w = g_new(float, WINDOW);
    const gint64 have = total - start;
    for (gint64 i = 0; i < WINDOW; i++) {
      /* np.pad(…, mode="symmetric"): the edge sample repeated, then back */
      gint64 s = i;
      while (s >= have) { s = 2 * have - 1 - s; if (s < 0) { s = -s - 1; } }
      w[i] = audio[start + s];
    }
    run_window(&r, start, w);
    g_free(w);
  }
  skim_drtty_merge_finish(r.merge, total, r.done);

  SkimDrttyIta2 d = { FALSE, !no_usos };
  GString *out = g_string_new(NULL);
  for (guint i = 0; i < r.done->len; i++) {
    const SkimDrttyToken *t = &g_array_index(r.done, SkimDrttyToken, i);
    if (raw) {
      g_string_append_printf(out, "%u ", t->code);
    } else {
      const char c = skim_drtty_ita2_step(&d, t->code);
      if (c) { g_string_append_c(out, c); }
    }
  }
  fputs(out->str, stdout);
  fputc('\n', stdout);
  g_string_free(out, TRUE);
  g_array_free(r.tok, TRUE);
  g_array_free(r.done, TRUE);
  skim_drtty_merge_free(r.merge);
  g_free(audio);
  return 0;
}
