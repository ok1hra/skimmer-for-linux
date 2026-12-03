/* drtty_kernel_test.c — gate drtty-kernel: the DeepRTTY network
 * (drtty_kernel.h).
 *
 *  A. The built-in blob loads on every encoder this CPU runs; a blob with
 *     one byte changed, another file's magic or a cut copy is refused.
 *  B. Every encoder against ONNX Runtime 1.32 on the model itself, through
 *     the tiles of tests/drtty/ (tools/deeprtty_extract.py --fixture: real
 *     RTTY at +10 and −6 dB in 12-s windows, a 4-s window, noise): the
 *     probabilities within 1e-4 (|Δ p|) and the same greedy path.
 *  C. Every encoder against the plain-array one on cut windows (9 frames
 *     up to the whole 12 s): |Δ p| ≤ 1e-4, the same greedy path.
 *  D. The network reads: the +10 dB tile's ITA2 codes are "CQ TEST JA1ABC
 *     JA1ABC DL5XYZ 599 …", on every encoder; the noise tile reads nothing.
 *
 *   ionospotter-drtty-kernel-test DIR   (DIR = tests/drtty)
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "engine/drtty_kernel.h"

#include <gio/gio.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

extern GResource *skim_drtty_weights_get_resource(void);

static int g_fail = 0;
#define CHECK(cond, ...) do { if (!(cond)) { g_fail++; printf("FAIL: "); printf(__VA_ARGS__); \
                              printf("\n"); } } while (0)

typedef struct {
  char   name[32];
  guint  T, T1;
  float *in, *out;
} Case;

static float *load_f32(const char *dir, const char *name, const char *ext, gsize want) {
  char *fn = g_strdup_printf("%s/%s.%s.f32", dir, name, ext);
  gchar *buf = NULL;
  gsize len = 0;
  GError *e = NULL;
  if (!g_file_get_contents(fn, &buf, &len, &e)) {
    printf("FAIL: %s\n", e->message);
    g_error_free(e);
    g_free(fn);
    return NULL;
  }
  g_free(fn);
  if (len != want * sizeof(float)) {
    printf("FAIL: %s.%s: %zu bytes, expected %zu\n", name, ext, len, want * sizeof(float));
    g_free(buf);
    return NULL;
  }
  return (float *)buf;
}

static GPtrArray *load_cases(const char *dir) {
  GPtrArray *cs = g_ptr_array_new();
  char *fn = g_build_filename(dir, "cases.txt", NULL);
  gchar *txt = NULL;
  if (!g_file_get_contents(fn, &txt, NULL, NULL)) {
    printf("FAIL: no %s\n", fn);
    g_free(fn);
    return cs;
  }
  g_free(fn);
  gchar **lines = g_strsplit(txt, "\n", -1);
  for (gchar **l = lines; *l; l++) {
    if (!**l || **l == '#') { continue; }
    Case *c = g_new0(Case, 1);
    if (sscanf(*l, "%31s %u %u", c->name, &c->T, &c->T1) != 3 ||
        c->T1 != skim_drtty_output_frames(c->T)) {
      printf("FAIL: cases.txt: %s\n", *l);
      g_free(c);
      continue;
    }
    c->in = load_f32(dir, c->name, "in", (gsize)c->T * SKIM_DRTTY_BINS);
    c->out = load_f32(dir, c->name, "out", (gsize)c->T1 * SKIM_DRTTY_CLASSES);
    if (!c->in || !c->out) {
      g_fail++;
      g_free(c->in);
      g_free(c->out);
      g_free(c);
      continue;
    }
    g_ptr_array_add(cs, c);
  }
  g_strfreev(lines);
  g_free(txt);
  return cs;
}

/* max |exp(a) − exp(b)| over n log-probs */
static double max_pdiff(const float *a, const float *b, gsize n) {
  double d = 0.0;
  for (gsize i = 0; i < n; i++) { d = MAX(d, fabs(exp((double)a[i]) - exp((double)b[i]))); }
  return d;
}

/* the greedy path's frames that differ */
static guint path_diff(const float *a, const float *b, guint T1) {
  guint n = 0;
  for (guint t = 0; t < T1; t++) {
    guint ia = 0, ib = 0;
    for (guint k = 1; k < SKIM_DRTTY_CLASSES; k++) {
      if (a[(gsize)t * SKIM_DRTTY_CLASSES + k] > a[(gsize)t * SKIM_DRTTY_CLASSES + ia]) { ia = k; }
      if (b[(gsize)t * SKIM_DRTTY_CLASSES + k] > b[(gsize)t * SKIM_DRTTY_CLASSES + ib]) { ib = k; }
    }
    n += ia != ib;
  }
  return n;
}

/* greedy CTC -> ITA2 text (LTRS/FIGS, unshift on space) */
static char *read_text(const float *lp, guint T1) {
  static const char *ltr = "\0E\nA SIU\rDRJNFCKTZLWHYPQOBG\0MXV\0";
  static const char *fig = "\0003\n- \a87\r$4',!:(5\")2#6019?&\0./;\0";
  GString *s = g_string_new(NULL);
  gboolean figs = FALSE;
  int prev = -1;
  for (guint t = 0; t < T1; t++) {
    int best = 0;
    for (int k = 1; k < SKIM_DRTTY_CLASSES; k++) {
      if (lp[(gsize)t * SKIM_DRTTY_CLASSES + k] > lp[(gsize)t * SKIM_DRTTY_CLASSES + best]) { best = k; }
    }
    if (best == SKIM_DRTTY_BLANK) { prev = -1; continue; }
    if (best == prev) { continue; }
    prev = best;
    if (best == SKIM_DRTTY_LTRS) { figs = FALSE; }
    else if (best == SKIM_DRTTY_FIGS) { figs = TRUE; }
    else if (best == SKIM_DRTTY_NUL) { }
    else {
      g_string_append_c(s, (figs ? fig : ltr)[best]);
      if (best == SKIM_DRTTY_SPACE) { figs = FALSE; }
    }
  }
  return g_string_free(s, FALSE);
}

int main(int argc, char **argv) {
  if (argc != 2) {
    fprintf(stderr, "usage: %s DIR (tests/drtty)\n", argv[0]);
    return 2;
  }
  /* ---- A */
  SkimDcw4Isa isas[3];
  const guint nisa = skim_dcw4_isas_available(isas);
  SkimDrttyNet *net[3] = { NULL, NULL, NULL };
  for (guint i = 0; i < nisa; i++) {
    GError *e = NULL;
    net[i] = skim_drtty_net_new_builtin(isas[i], &e);
    CHECK(net[i] != NULL, "the built-in blob on %s: %s", skim_dcw4_isa_name(isas[i]),
          e ? e->message : "");
    if (e) { g_error_free(e); }
  }
  const char *shared_err = NULL;
  CHECK(skim_drtty_net_shared(&shared_err) != NULL, "the shared net loads: %s", shared_err);
  {
    GBytes *bytes = g_resource_lookup_data(skim_drtty_weights_get_resource(),
                                           "/ionospotter/drtty/deeprtty.bin", 0, NULL);
    gsize len = 0;
    const guint8 *p = g_bytes_get_data(bytes, &len);
    guint8 *copy = g_memdup2(p, len);
    GError *err = NULL;
    copy[len / 2] ^= 1;
    SkimDrttyNet *n2 = skim_drtty_net_new(copy, len, TRUE, SKIM_DCW4_ISA_AUTO, &err);
    CHECK(n2 == NULL && err && strstr(err->message, "sha256"), "one byte changed is refused");
    g_clear_error(&err);
    copy[len / 2] ^= 1;
    memcpy(copy, "DCWNARW1", 8);
    n2 = skim_drtty_net_new(copy, len, FALSE, SKIM_DCW4_ISA_AUTO, &err);
    CHECK(n2 == NULL && err, "another file's magic is refused");
    g_clear_error(&err);
    memcpy(copy, "DRTTYNN1", 8);
    n2 = skim_drtty_net_new(copy, len / 3, FALSE, SKIM_DCW4_ISA_AUTO, &err);
    CHECK(n2 == NULL && err, "a cut copy is refused");
    g_clear_error(&err);
    n2 = skim_drtty_net_new(copy, len, FALSE, SKIM_DCW4_ISA_AUTO, &err);
    CHECK(n2 != NULL, "the copy itself loads unverified");
    skim_drtty_net_free(n2);
    g_free(copy);
    g_bytes_unref(bytes);
  }

  GPtrArray *cases = load_cases(argv[1]);
  CHECK(cases->len >= 4, "tests/drtty has its cases (%u)", cases->len);

  /* ---- B and D: every encoder against ONNX Runtime */
  for (guint i = 0; i < nisa; i++) {
    if (!net[i]) { continue; }
    for (guint k = 0; k < cases->len; k++) {
      const Case *c = cases->pdata[k];
      float *lp = g_new(float, (gsize)c->T1 * SKIM_DRTTY_CLASSES);
      const gint64 t0 = g_get_monotonic_time();
      skim_drtty_net_run(net[i], c->in, c->T, lp, isas[i]);
      const double ms = (double)(g_get_monotonic_time() - t0) / 1000.0;
      const double d = max_pdiff(lp, c->out, (gsize)c->T1 * SKIM_DRTTY_CLASSES);
      const guint pd = path_diff(lp, c->out, c->T1);
      printf("%-7s %-7s T %4u: |Δ p| %.2e against ONNX Runtime, path %s (%.1f ms)\n",
             skim_dcw4_isa_name(isas[i]), c->name, c->T, d, pd ? "DIFFERS" : "same", ms);
      CHECK(d <= 1e-4, "%s %s: |Δ p| %.2e against ONNX Runtime", skim_dcw4_isa_name(isas[i]),
            c->name, d);
      CHECK(pd == 0, "%s %s: greedy path differs in %u frames", skim_dcw4_isa_name(isas[i]),
            c->name, pd);
      char *txt = read_text(lp, c->T1);
      if (strcmp(c->name, "msg+10") == 0) {
        CHECK(g_str_has_prefix(txt, "CQ TEST JA1ABC JA1ABC DL5XYZ 599 "),
              "%s: msg+10 reads \"%s\"", skim_dcw4_isa_name(isas[i]), txt);
      } else if (strcmp(c->name, "noise") == 0) {
        CHECK(strlen(txt) <= 1, "%s: noise reads \"%s\"", skim_dcw4_isa_name(isas[i]), txt);
      }
      if (i == 0) { printf("        reads \"%s\"\n", txt); }
      g_free(txt);
      g_free(lp);
    }
  }

  /* ---- C: cut windows, every encoder against the plain-array one */
  SkimDrttyNet *gen = NULL;
  for (guint i = 0; i < nisa; i++) { if (isas[i] == SKIM_DCW4_ISA_GENERIC) { gen = net[i]; } }
  if (gen && cases->len) {
    const Case *c = cases->pdata[0];
    const guint Ts[] = { 9, 10, 64, 125, 533, 1000, c->T };
    for (guint j = 0; j < G_N_ELEMENTS(Ts); j++) {
      const guint T = MIN(Ts[j], c->T), T1 = skim_drtty_output_frames(T);
      float *tile = g_memdup2(c->in, (gsize)T * SKIM_DRTTY_BINS * sizeof(float));
      float *ref = g_new(float, (gsize)T1 * SKIM_DRTTY_CLASSES);
      float *lp = g_new(float, (gsize)T1 * SKIM_DRTTY_CLASSES);
      skim_drtty_net_run(gen, tile, T, ref, SKIM_DCW4_ISA_GENERIC);
      for (guint i = 0; i < nisa; i++) {
        if (!net[i] || net[i] == gen) { continue; }
        skim_drtty_net_run(net[i], tile, T, lp, isas[i]);
        const double d = max_pdiff(lp, ref, (gsize)T1 * SKIM_DRTTY_CLASSES);
        const guint pd = path_diff(lp, ref, T1);
        CHECK(d <= 1e-4 && pd == 0, "T %u %s: |Δ p| %.2e, path %u frames off against generic", T,
              skim_dcw4_isa_name(isas[i]), d, pd);
      }
      g_free(tile);
      g_free(ref);
      g_free(lp);
    }
  }

  for (guint k = 0; k < cases->len; k++) {
    Case *c = cases->pdata[k];
    g_free(c->in);
    g_free(c->out);
    g_free(c);
  }
  g_ptr_array_free(cases, TRUE);
  for (guint i = 0; i < nisa; i++) { skim_drtty_net_free(net[i]); }
  printf(g_fail ? "drtty-kernel: %d FAILED\n" : "drtty-kernel: all passed\n", g_fail);
  return g_fail ? 1 : 0;
}
