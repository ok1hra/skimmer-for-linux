/* drtty_kws.c — see drtty_kws.h. The free-ends CTC is dcw4_callread.c's
 * skim_dcw4_kws_score on ITA2 codes (33 classes, blank 32); the reader
 * follows dcw4_callread's rule (a dictionary call that beats the raw
 * reading and every other candidate by sep).
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "drtty_kws.h"

#include <math.h>
#include <string.h>

#include "callsign.h"
#include "drtty_kernel.h"

#define NC        SKIM_DRTTY_CLASSES
#define BLANK     SKIM_DRTTY_BLANK
#define MAXL      SKIM_DRTTY_KWS_MAXCODES
#define MAX_CAND  64
#define MAX_VAR   12

static const char LTR[32] = "\0E\nA SIU\rDRJNFCKTZLWHYPQOBG\0MXV";
static const char FIG[32] = "\0003\n- \a87\r$4',!:(5\")2#6019?&\0./;";

static inline double lse2(double a, double b) {
  if (a == -INFINITY) { return b; }
  if (b == -INFINITY) { return a; }
  return a > b ? a + log1p(exp(b - a)) : b + log1p(exp(a - b));
}

/* the code of c among the letters (1) or the figures (2), 0 none */
static int code_of(char c, int *which) {
  for (int k = 1; k < 32; k++) {
    if (k == SKIM_DRTTY_SPACE || k == SKIM_DRTTY_LF || k == SKIM_DRTTY_CR) { continue; }
    if (LTR[k] == c && LTR[k]) { *which = 1; return k; }
  }
  for (int k = 1; k < 32; k++) {
    if (k == SKIM_DRTTY_SPACE || k == SKIM_DRTTY_LF || k == SKIM_DRTTY_CR) { continue; }
    if (FIG[k] == c && FIG[k] && FIG[k] != '\a') { *which = 2; return k; }
  }
  return 0;
}

guint skim_drtty_ita2_codes(const char *text, gboolean lead_ltrs, guint8 *codes, guint max) {
  guint n = 0;
  int state = 1;                       /* letters: after a space (unshift on space) */
  for (const char *p = text; *p; p++) {
    int which = 0;
    const int k = code_of(*p, &which);
    if (!k) { return 0; }
    if (which != state || (p == text && lead_ltrs && which == 1)) {
      if (n + 1 >= max) { return 0; }
      codes[n++] = which == 1 ? SKIM_DRTTY_LTRS : SKIM_DRTTY_FIGS;
      state = which;
    }
    if (n >= max) { return 0; }
    codes[n++] = (guint8)k;
  }
  return n;
}

double skim_drtty_kws_codes(const float *rows, guint n, const guint8 *lab, guint L, double pen) {
  if (L == 0 || L > MAXL || n == 0) { return -INFINITY; }
  const int S = 2 * (int)L + 1;
  double a[2 * MAXL + 1], b[2 * MAXL + 1], f0 = 0.0, f1 = -INFINITY;
  for (int s = 0; s < S; s++) { a[s] = -INFINITY; }
  for (guint t = 0; t < n; t++) {
    const float *r = rows + (gsize)t * NC;
    int am = 0;
    for (int k = 1; k < NC; k++) { if (r[k] > r[am]) { am = k; } }
    const double m = r[am] - (am != BLANK ? pen : 0.0);    /* the filler's frame */
    if (t == 0) {
      f0 = m;
      f1 = -INFINITY;
      a[0] = r[BLANK];
      a[1] = r[lab[0]];
      continue;
    }
    for (int s = 0; s < S; s++) {
      double v = a[s];
      if (s >= 1) { v = lse2(v, a[s - 1]); }
      if (s >= 2 && (s & 1) && lab[s / 2] != lab[s / 2 - 1]) { v = lse2(v, a[s - 2]); }
      if (s == 0 || s == 1) { v = lse2(v, f0); }           /* start after the filler */
      b[s] = v + ((s & 1) ? r[lab[s / 2]] : r[BLANK]);
    }
    f1 = lse2(f1, lse2(a[S - 1], a[S - 2])) + m;          /* end, then the filler */
    f0 = f0 + m;
    memcpy(a, b, (gsize)S * sizeof(double));
  }
  return lse2(f1, lse2(a[S - 1], a[S - 2]));
}

double skim_drtty_kws_score(const float *rows, guint n, const char *call, double pen,
                            double lost_pen) {
  guint8 base[MAXL], lead[MAXL];
  const guint nb = skim_drtty_ita2_codes(call, FALSE, base, MAXL);
  if (!nb) { return -INFINITY; }
  double s = skim_drtty_kws_codes(rows, n, base, nb, pen);
  const guint nl = skim_drtty_ita2_codes(call, TRUE, lead, MAXL);
  if (nl && nl != nb) { s = lse2(s, skim_drtty_kws_codes(rows, n, lead, nl, pen)); }
  /* each shift lost on the way (the receiver missed it): its code gone */
  guint vars = 0;
  for (guint i = 0; i < nb && vars < MAX_VAR; i++) {
    if (base[i] != SKIM_DRTTY_FIGS && base[i] != SKIM_DRTTY_LTRS) { continue; }
    guint8 v[MAXL];
    guint nv = 0;
    for (guint j = 0; j < nb; j++) { if (j != i) { v[nv++] = base[j]; } }
    s = lse2(s, skim_drtty_kws_codes(rows, n, v, nv, pen) - lost_pen);
    vars++;
  }
  return s;
}

void skim_drtty_callread_config_default(SkimDrttyCallreadConfig *cfg) {
  cfg->sep = 2.0;
  cfg->pen = 0.5;
  cfg->lost_pen = 3.0;
}

/* the same code's other reading: a letter's figure, a figure's letter */
static char other(char c) {
  int which = 0;
  const int k = code_of(c, &which);
  if (!k) { return 0; }
  const char o = which == 1 ? FIG[k] : LTR[k];
  return o && o != '\a' && o != '\n' && o != '\r' && o != ' ' ? o : 0;
}

guint skim_drtty_other_shift(const char *raw, char (*out)[16], guint max) {
  /* A lost shift leaves no mark in the text: "JAQABC" hides JA1ABC. Each
   * character whose code reads as a letter and as a digit or / (the top
   * row Q…P ↔ 1…0, X ↔ /) may be the other one; every subset of them
   * (the first 5) is a reading. */
  const gsize len = strlen(raw);
  if (len == 0 || len >= 16) { return 0; }
  guint pos[5], np = 0;
  for (gsize i = 0; i < len && np < 5; i++) {
    const char o = other(raw[i]);
    if (o && (g_ascii_isdigit(o) || o == '/' || g_ascii_isdigit(raw[i]) || raw[i] == '/')) {
      pos[np++] = (guint)i;
    }
  }
  guint n = 0;
  for (guint mask = 1; mask < (1u << np) && n < max; mask++) {
    char w[16];
    g_strlcpy(w, raw, sizeof w);
    for (guint b = 0; b < np; b++) {
      if ((mask >> b) & 1) { w[pos[b]] = other(raw[pos[b]]); }
    }
    gboolean dup = FALSE;
    for (guint j = 0; j < n && !dup; j++) { dup = strcmp(out[j], w) == 0; }
    if (!dup) { g_strlcpy(out[n++], w, 16); }
  }
  return n;
}

static gboolean seen(char (*cand)[SKIM_CALLSIGN_NEAR_LEN], guint n, const char *w) {
  for (guint i = 0; i < n; i++) { if (strcmp(cand[i], w) == 0) { return TRUE; } }
  return FALSE;
}

gboolean skim_drtty_callread(const SkimDrttyCallreadConfig *cfg, const float *rows, guint n,
                             const char *raw, SkimDrttyCallreadResult *res) {
  memset(res, 0, sizeof *res);
  const gsize rl = strlen(raw);
  if (rl < 3 || rl >= SKIM_CALLSIGN_NEAR_LEN) { return FALSE; }
  /* a reading MASTER.SCP knows stands: with free ends a sure character
   * dropped at the end costs only its filler (~1 nat), so a shorter
   * dictionary call could take a real one's place (JARTS 40 m: EA2WT →
   * EA2W, 9A1A → 9A1V, both readings confirmed by RBN) */
  if (skim_callsign_dict_has(raw)) { return FALSE; }
  char cand[MAX_CAND][SKIM_CALLSIGN_NEAR_LEN];
  guint nc = skim_callsign_dict_near(raw, cand, MAX_CAND / 2);
  char alt[8][16];
  const guint na = skim_drtty_other_shift(raw, alt, 8);
  for (guint i = 0; i < na && nc < MAX_CAND; i++) {
    if (skim_callsign_dict_has(alt[i]) && !seen(cand, nc, alt[i])) {
      g_strlcpy(cand[nc++], alt[i], SKIM_CALLSIGN_NEAR_LEN);
    }
    char near[MAX_CAND][SKIM_CALLSIGN_NEAR_LEN];
    const guint nn = skim_callsign_dict_near(alt[i], near, 8);
    for (guint j = 0; j < nn && nc < MAX_CAND; j++) {
      if (!seen(cand, nc, near[j])) { g_strlcpy(cand[nc++], near[j], SKIM_CALLSIGN_NEAR_LEN); }
    }
  }
  if (nc == 0) { return FALSE; }
  const double raw_score = skim_drtty_kws_score(rows, n, raw, cfg->pen, cfg->lost_pen);
  res->raw_score = raw_score;
  res->candidates = nc + 1;
  double best = -INFINITY, second = -INFINITY;
  guint bi = 0;
  for (guint i = 0; i < nc; i++) {
    const double sc = strcmp(cand[i], raw) == 0
                          ? raw_score
                          : skim_drtty_kws_score(rows, n, cand[i], cfg->pen, cfg->lost_pen);
    if (sc > best) {
      second = MAX(second, best);
      best = sc;
      bi = i;
    } else {
      second = MAX(second, sc);
    }
  }
  if (strcmp(cand[bi], raw) == 0) { return FALSE; }          /* the reading stands */
  second = MAX(second, raw_score);                           /* … and must be beaten */
  if (best == -INFINITY || best - second < cfg->sep) { return FALSE; }
  g_strlcpy(res->call, cand[bi], sizeof res->call);
  res->call_score = best;
  res->margin = best - second;
  return TRUE;
}
