/* callev.c — the evidence extractor (callev.h). A port of the prototype
 * /var/tmp/extract/proto/ev.py + l2.py + words.py (pieces) + calls.py
 * (tokens), measured there against CW Skimmer and RBN on CQWW 2026; the
 * names follow it so the two can be read side by side.
 *
 * Part of skimmer-for-linux. GPL-3.0-or-later.
 */
#include "callev.h"

#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "callsign.h"
#include "dcw4_callread.h"
#include "drtty_kws.h"

#define NC     42                      /* CW v4's classes, its blank 41:     */
#define FPS    31.25                   /* … a word's own nc / fps say (RTTY) */

/* ---- the knobs (ev.py DEF, l2.py DEF) ----------------------------------------- */

typedef struct {
  double track_hz, track_ttl, vf, vl, vmax, turn_gap;
  double caller_window, own_ratio, link_gap, link_df, link_dl, other_df, other_dl;
  double respot, voice_live, runner_window;
  int    own_need, near_min;
  double near_ratio, persist, busy_s;
  int    dom;
  double dom_ratio, dom_s, scp_tau;
  int    scp_n;
  /* the call evidence */
  double rho, prior_nonscp, prior_invalid, tau, cons, kws;
  double cut_df, cut_dl;               /* a word cut at a jump in offset (Hz), level (dB) */
  int    max_occ, near_n, join_short;
  int    turn_own;                     /* 1: a word closes its own track's turn only (others by the clock) */
  double turn_lag;                     /* turn_own: how late another track's word may be (s; 0 = TICK_LATE_S) */
  int    cq_glue;                      /* 1 (CW): "CQCQCQDE", "CQDE<call>", "DE<call>" taken apart */
  /* a quiet band (fewer than q_hi of its spots in the last q_win s): the
   * rules of a QSO ("<call> DE <call2>", "CQ SKCC", "… K") and a lower
   * proof for a call MASTER.SCP does not know — tau down to tau_q at q_lo
   * spots, read in q_turns turns of its own or named by its partner */
  int    qso;                          /* bits: QSO_* (0 = off)              */
  double q_lo, q_hi, q_win, tau_q;
  int    q_turns;
  /* the mode: CW v4's words or DeepRTTY's */
  gboolean rtty;
  const double *pcal;                  /* the calibration's weights          */
} Knobs;

/* a quiet band's rules (Knobs.qso) */
enum {
  QSO_CQX  = 1,                        /* "CQSKCC", "CQDX": a CQ             */
  QSO_ONLY = 2,                        /* "SQ6JAN SQ6 AN K": calls only      */
  QSO_DE   = 4,                        /* "<call> DE <call2>": call2 sends, call its partner */
  QSO_PDE  = 8,                        /* "<call> DE" | "<call2>": call2 sends */
  QSO_TAU  = 16,                       /* a non-SCP call's lower proof       */
  QSO_ALL  = 31,
};

static const Knobs BASE = {
  .track_hz = 60.0, .track_ttl = 300.0, .vf = 2.5, .vl = 8.0, .vmax = 1.0, .turn_gap = 1.5,
  .caller_window = 600.0, .own_ratio = 2.0, .link_gap = 3.0, .link_df = 4.0, .link_dl = 12.0,
  .other_df = 4.0, .other_dl = 8.0, .respot = 600.0, .voice_live = 45.0, .runner_window = 90.0,
  .own_need = 1, .near_min = 2, .near_ratio = 1.5, .persist = 8.0, .busy_s = 180.0,
  .dom = 3, .dom_ratio = 3.0, .dom_s = 120.0, .scp_tau = 0.9, .scp_n = 1,
  .rho = 1.0, .prior_nonscp = -3.0, .prior_invalid = -1.0, .tau = 0.95, .cons = 1.5, .kws = 0.5,
  .max_occ = 12, .near_n = 24, .join_short = 1, .cut_df = 8.0, .cut_dl = 15.0,
};

/* The calibrated P that a group's call is right (truth/fit.py's logistic
 * over MASTER.SCP, ln(reads) and the margin, fitted on the dev band-hours
 * against RBN): intercept, SCP, margin (non-SCP, SCP), ln reads (non-SCP,
 * SCP). */
static const double PCAL_W[6] = {
  -2.9662630886575436, 3.416994034940059, 1.0282489510413775,
  1.6638169370067024, 0.41311032957922056, 0.6881439010596779,
};

/* RTTY's calibration: CW's until fitted on RTTY band-hours against RBN
 * (plan F8; docs/EXTRACTOR.md, RTTY) */
static const double PCAL_W_RTTY[6] = {
  -2.9662630886575436, 3.416994034940059, 1.0282489510413775,
  1.6638169370067024, 0.41311032957922056, 0.6881439010596779,
};

static const char *const PRESET_NAME[SKIM_CALLEV_N_PRESETS] = { "fast", "balanced", "strict" };

const char *skim_callev_preset_name(SkimCallevPreset p) {
  return p < SKIM_CALLEV_N_PRESETS ? PRESET_NAME[p] : "balanced";
}

gboolean skim_callev_preset_parse(const char *s, SkimCallevPreset *out) {
  for (int i = 0; s && i < SKIM_CALLEV_N_PRESETS; i++) {
    if (g_ascii_strcasecmp(s, PRESET_NAME[i]) == 0) { *out = (SkimCallevPreset)i; return TRUE; }
  }
  return FALSE;
}

static Knobs preset_knobs(SkimCallevPreset p) {
  Knobs k = BASE;
  k.pcal = PCAL_W;
  /* CW off a contest (2026-12-04, a 2.5-h 80/40 m recording against RBN; CQWW
   * against it): "CQCQCQDE" glued by v4 is a marker, a weak station's QSB keeps
   * one voice (5 Hz / 15 dB), and a turn spans a 3-s gap — so "CQ CQ DE <call>
   * <call>" links its call to its CQ. 80/40 m: recall 59.4 → see EXTRACTOR.md */
  k.cq_glue = 1;
  k.vf = 5.0;
  k.vl = 15.0;
  k.turn_gap = 3.0;
  /* a quiet band (2026-12-04, Dan: "the lower proof tied to the band's spots
   * of the last five minutes; who calls whom in a QSO"): off a contest the
   * recording's bands had 2–5 spots in 5 min (at most 13), CQWW 70 (10 %
   * under 26) — a contest band keeps every rule as it was */
  k.qso = QSO_ALL;
  k.q_lo = 10.0;
  k.q_hi = 25.0;
  k.q_win = 300.0;
  k.tau_q = 0.60;
  k.q_turns = 2;
  switch (p) {
  case SKIM_CALLEV_FAST:   k.dom = 3; k.dom_ratio = 3.0; k.scp_tau = 0.85; break;   /* q13 */
  case SKIM_CALLEV_STRICT: k.dom = 3; k.dom_ratio = 3.0; k.scp_tau = 0.95; break;   /* q10 */
  default:                 k.dom = 2; k.dom_ratio = 2.0; k.scp_tau = 0.90; break;   /* q12 */
  }
  return k;
}

/* RTTY's presets q13 / q12 / q10: CW's proof for a call read once and its
 * dominance, on a wider track (an RTTY signal is 250 Hz wide, two runners
 * sit ≥ 300 Hz apart) and coarser voices — a character's own pair centre
 * and level scatter more than a CW tone's: voices 20 Hz / 8 dB apart, a
 * word cut at a 20 Hz jump (8 Hz cut callers' calls into fragments that
 * went out as busts). JARTS 40 m, 6 dev band-hours against RBN (docs/
 * EXTRACTOR.md, RTTY). */
static Knobs preset_knobs_rtty(SkimCallevPreset p) {
  Knobs k = preset_knobs(p);
  k.rtty = TRUE;
  k.pcal = PCAL_W_RTTY;
  k.cq_glue = 0;                       /* CW's off-contest changes: not RTTY's */
  k.qso = 0;
  k.turn_gap = BASE.turn_gap;
  k.track_hz = 100.0;
  k.vf = 20.0;
  k.vl = 8.0;
  k.cut_df = 20.0;
  return k;
}

/* ---- words --------------------------------------------------------------------- */

SkimCallevWord *skim_callev_word_new(void) {
  SkimCallevWord *w = g_new0(SkimCallevWord, 1);
  w->lvl = w->flo = w->off = w->dit = w->wsnr = NAN;
  w->nc = NC;
  w->fps = FPS;
  for (guint i = 0; i < SKIM_CALLEV_MAXCH; i++) { w->cl[i] = w->co[i] = NAN; }
  return w;
}

void skim_callev_word_free(SkimCallevWord *w) {
  if (!w) { return; }
  g_free(w->q);
  g_free(w);
}

/* ---- a word's record (SKIM_DCW4_WTAP's JSON line): numbers, null, plain strings */

static const char *field(const char *line, const char *key) {
  char pat[32];
  g_snprintf(pat, sizeof pat, "\"%s\":", key);
  const char *p = strstr(line, pat);
  return p ? p + strlen(pat) : NULL;
}

static double num_at(const char *p, const char **end) {
  if (!p) { if (end) { *end = NULL; } return NAN; }
  if (strncmp(p, "null", 4) == 0) { if (end) { *end = p + 4; } return NAN; }
  char *e;
  const double v = g_ascii_strtod(p, &e);
  if (end) { *end = e; }
  return e == p ? NAN : v;
}

static double num(const char *line, const char *key) { return num_at(field(line, key), NULL); }

static void str(const char *line, const char *key, char *out, gsize size) {
  out[0] = '\0';
  const char *p = field(line, key);
  if (!p || *p != '"') { return; }
  p++;
  gsize n = 0;
  while (*p && *p != '"' && n + 1 < size) { out[n++] = *p++; }
  out[n] = '\0';
}

/* a number array into out[], its length (≤ max) */
static guint arr(const char *line, const char *key, double *out, guint max) {
  const char *p = field(line, key);
  if (!p || *p != '[') { return 0; }
  p++;
  guint n = 0;
  while (*p && *p != ']') {
    const char *e;
    const double v = num_at(p, &e);
    if (!e || e == p) { break; }
    if (n < max) { out[n] = v; }
    n++;
    p = e;
    if (*p == ',') { p++; }
  }
  return MIN(n, max);
}

SkimCallevWord *skim_callev_word_parse(const char *l) {
  SkimCallevWord *w = skim_callev_word_new();
  w->d0 = num(l, "d0");
  w->d1 = num(l, "d1");
  w->fhz = num(l, "fhz");
  str(l, "w", w->text, sizeof w->text);
  str(l, "fix", w->fix, sizeof w->fix);
  double cs[2 * SKIM_CALLEV_MAXCH];
  const guint ncs = arr(l, "cs", cs, 2 * SKIM_CALLEV_MAXCH);
  w->n = ncs / 2;
  for (guint i = 0; i < 2 * w->n; i++) { w->cs[i] = (gint32)cs[i]; }
  w->lvl = num(l, "lvl");
  w->flo = num(l, "flo");
  w->wsnr = num(l, "wsnr");
  w->off = num(l, "off");
  w->dit = num(l, "dit");
  arr(l, "cl", w->cl, SKIM_CALLEV_MAXCH);
  arr(l, "co", w->co, SKIM_CALLEV_MAXCH);
  const double nc = num(l, "nc"), fps = num(l, "fps");
  if (isfinite(nc) && nc >= 2 && nc <= 64) { w->nc = (guint)nc; }
  if (isfinite(fps) && fps > 0) { w->fps = fps; }
  const double r0 = num(l, "r0");
  w->r0 = isfinite(r0) ? (gint32)r0 : -4;
  const char *rp = field(l, "rows");
  if (rp && *rp == '"') {
    rp++;
    const char *e = strchr(rp, '"');
    char *b64 = g_strndup(rp, e ? (gsize)(e - rp) : strlen(rp));
    gsize qn = 0;
    w->q = g_base64_decode(b64, &qn);
    w->nrows = (guint)(qn / w->nc);
    g_free(b64);
  }
  if (!w->text[0]) { skim_callev_word_free(w); return NULL; }
  return w;
}

/* A word kept while a piece of it may still be heard (its rows). */
typedef struct {
  SkimCallevWord *w;
  int             ref;
  gboolean        has_cl;              /* cl/co measured (the record had them) */
} Word;

static Word *word_ref(Word *w) { w->ref++; return w; }

static void word_unref(Word *w) {
  if (w && --w->ref == 0) {
    skim_callev_word_free(w->w);
    g_free(w);
  }
}

static double word_f(const SkimCallevWord *w) {
  return isfinite(w->off) ? w->fhz + w->off : w->hz;
}

/* rows of characters a..b ± 4 frames, float log-posteriors (words.py
 * span_rows). *n = their count. */
static float *span_rows(const SkimCallevWord *w, guint a, guint b, guint *n) {
  const guint nch = w->n;
  *n = 0;
  if (!nch || !w->q) { return NULL; }
  a = MIN(a, nch - 1);
  b = MIN(b, nch - 1);
  const gint64 f0 = (gint64)w->cs[2 * a] - w->r0 - 4;
  const gint64 f1 = (gint64)w->cs[2 * b + 1] - w->r0 + 4;
  const gint64 lo = MAX(f0, 0), hi = MIN(f1 + 1, (gint64)w->nrows);
  if (hi <= lo) { return NULL; }
  *n = (guint)(hi - lo);
  const guint nc = w->nc;
  float *r = g_new(float, (gsize)*n * nc);
  for (guint i = 0; i < *n; i++) {
    const guint8 *q = w->q + (gsize)(lo + i) * nc;
    float *o = r + (gsize)i * nc;
    if (q[0] == 255) {
      for (guint k = 0; k < nc; k++) { o[k] = -30.0f; }
      o[nc - 1] = 0.0f;                /* the blank */
    } else {
      for (guint k = 0; k < nc; k++) { o[k] = -(float)q[k] / 4.0f; }
    }
  }
  return r;
}

/* ---- pieces: a word cut where its characters' voice changes (words.py) -------- */

typedef struct {
  Word  *w;
  guint  a, b;                         /* characters a..b (inclusive)       */
  char   text[SKIM_CALLEV_MAXCH + 1];
  double f, lvl;
  double t0, t1, te;
} Piece;

static void piece_times(Piece *p) {
  const SkimCallevWord *w = p->w->w;
  const guint ncs = 2 * w->n;
  if (!ncs) { p->t0 = w->t0; p->t1 = w->t1; p->te = w->te; return; }
  p->t0 = w->t0 + (w->cs[MIN(2 * p->a, ncs - 2)] - w->cs[0]) / w->fps;
  p->t1 = w->t0 + (w->cs[MIN(2 * p->b + 1, ncs - 1)] - w->cs[0]) / w->fps;
  p->te = w->te;
}

static int dcmp(const void *a, const void *b) {
  const double x = *(const double *)a, y = *(const double *)b;
  return x < y ? -1 : x > y;
}

/* the upper median of the finite values of v[a..b) (words.py _med); NAN = none */
static double med(const double *v, guint a, guint b) {
  double s[SKIM_CALLEV_MAXCH];
  guint n = 0;
  for (guint i = a; i < b; i++) { if (isfinite(v[i])) { s[n++] = v[i]; } }
  if (!n) { return NAN; }
  qsort(s, n, sizeof *s, dcmp);
  return s[n / 2];
}

static double cut_cost(const SkimCallevWord *w, guint a, guint b, double df, double dl) {
  const double fo = med(w->co, a, b), lo = med(w->cl, a, b);
  double c = 0.0;
  for (guint i = a; i < b; i++) {
    if (isfinite(w->co[i]) && isfinite(fo)) { c += fabs(w->co[i] - fo) / df; }
    if (isfinite(w->cl[i]) && isfinite(lo)) { c += fabs(w->cl[i] - lo) / dl; }
  }
  return c;
}

/* the change point of characters a..b-1, or -1 (words.py _cut) */
static int cut_at(const SkimCallevWord *w, guint a, guint b, double df, double dl) {
  int best = -1;
  double bj = 0.0;
  const double whole = cut_cost(w, a, b, df, dl);
  for (guint i = a + 1; i < b; i++) {
    const double fo = med(w->co, a, i), lo = med(w->cl, a, i);
    const double fn = med(w->co, i, b), ln = med(w->cl, i, b);
    if (!isfinite(fo) || !isfinite(lo) || !isfinite(fn) || !isfinite(ln)) { continue; }
    if (w->nc == NC && fabs(fo) > 40 && fabs(fn) > 40) { continue; }   /* both on CW's edge bins */
    const double jf = fabs(fn - fo), jl = fabs(ln - lo);
    const guint left = i - a, right = b - i, mn = MIN(left, right);
    const gboolean ok = (jf > df && mn >= 2) || (jf > 2 * df && mn >= 1) || (jl > dl && mn >= 3);
    const double gain = whole - cut_cost(w, a, i, df, dl) - cut_cost(w, i, b, df, dl);
    if (ok && gain > bj) { best = (int)i; bj = gain; }
  }
  return best;
}

static int span_cmp(const void *a, const void *b) {
  const guint *x = a, *y = b;
  return (x[0] > y[0]) - (x[0] < y[0]);
}

/* the word's pieces (words.py pieces; CW df 8 Hz, dl 15 dB) into out[] */
static guint pieces(Word *wd, Piece *out, const Knobs *K) {
  const SkimCallevWord *w = wd->w;
  const guint n = (guint)strlen(w->text);
  Piece whole = { .w = wd, .a = 0, .b = n ? n - 1 : 0, .f = word_f(w), .lvl = w->lvl };
  g_strlcpy(whole.text, w->fix[0] ? w->fix : w->text, sizeof whole.text);
  piece_times(&whole);
  if (n > w->n || !wd->has_cl || n < 3) { out[0] = whole; return 1; }
  guint spans[SKIM_CALLEV_MAXCH][2], ns = 0;
  guint todo[SKIM_CALLEV_MAXCH][2], nt = 0;
  todo[nt][0] = 0; todo[nt][1] = n; nt++;
  while (nt) {
    nt--;
    const guint a = todo[nt][0], b = todo[nt][1];
    const int c = b - a >= 2 ? cut_at(w, a, b, K->cut_df, K->cut_dl) : -1;
    if (c < 0) {
      spans[ns][0] = a; spans[ns][1] = b; ns++;
    } else {
      todo[nt][0] = a; todo[nt][1] = (guint)c; nt++;
      todo[nt][0] = (guint)c; todo[nt][1] = b; nt++;
    }
  }
  if (ns == 1) { out[0] = whole; return 1; }
  qsort(spans, ns, sizeof spans[0], span_cmp);
  for (guint i = 0; i < ns; i++) {
    const guint a = spans[i][0], b = spans[i][1];
    const double fo = med(w->co, a, b), lo = med(w->cl, a, b);
    Piece *p = &out[i];
    memset(p, 0, sizeof *p);
    p->w = wd;
    p->a = a;
    p->b = b - 1;
    memcpy(p->text, w->text + a, b - a);
    p->text[b - a] = '\0';
    p->f = isfinite(fo) ? w->fhz + fo : word_f(w);
    p->lvl = isfinite(lo) ? lo : w->lvl;
    piece_times(p);
  }
  return ns;
}

/* ---- tokens (calls.py) --------------------------------------------------------- */

enum { K_M = 'M', K_U = 'U', K_P = 'P', K_C = 'C', K_N = 'N', K_X = 'X' };

static gboolean in_list(const char *t, const char *const *l) {
  for (; *l; l++) { if (strcmp(t, *l) == 0) { return TRUE; } }
  return FALSE;
}

static const char *const MARKERS[] = { "CQ", "TEST", "QRZ", "CQCQ", "CQT", "TST", "CQTEST", "QRZ?",
                                       "CQWW", "WW", NULL };
static const char *const TUS[] = { "TU", "TNX", "TKS", "R", "RR", NULL };

static gboolean all_digits(const char *s, gsize max) {
  gsize n = 0;
  for (; *s; s++, n++) { if (!g_ascii_isdigit(*s)) { return FALSE; } }
  return n <= max;
}

/* ^(5NN|599|ENN|55N|5N|NN|5NNN|59N|5NT|5TT)\d{0,4}$ */
static gboolean is_report(const char *t) {
  static const char *const R[] = { "5NN", "599", "ENN", "55N", "5N", "NN", "5NNN", "59N", "5NT",
                                   "5TT", NULL };
  for (const char *const *r = R; *r; r++) {
    const gsize n = strlen(*r);
    if (strncmp(t, *r, n) == 0 && all_digits(t + n, 4)) { return TRUE; }
  }
  return FALSE;
}

static char kind(const char *t) {
  if (in_list(t, MARKERS)) { return K_M; }
  if (in_list(t, TUS)) { return K_U; }
  if (is_report(t)) { return K_P; }
  if (skim_callsign_is_valid(t) || (strlen(t) >= 3 && skim_callsign_dict_has(t))) { return K_C; }
  if (*t && all_digits(t, G_MAXSIZE)) { return K_N; }
  return K_X;
}

typedef struct {
  char  tok[SKIM_CALLEV_MAXCH + 1];
  char  raw[SKIM_CALLEV_MAXCH + 1];
  char  k;
  guint a, b;                          /* characters in the word            */
} Token;

/* one word's text with glued markers taken apart (calls.py split) */
static guint split_text(const char *t, char out[2][SKIM_CALLEV_MAXCH + 1], gboolean rtty) {
  const gsize n = strlen(t);
  if (kind(t) != K_X) { g_strlcpy(out[0], t, sizeof out[0]); return 1; }
  static const char *const PRE_CW[] = { "TEST", "CQ", "TU", "QRZ", NULL };
  static const char *const PRE_RTTY[] = { "TEST", "CQ", "TU", "QRZ", "DE", NULL };
  const char *const *PRE = rtty ? PRE_RTTY : PRE_CW;
  static const char *const SUF[] = { "TEST", "CQ", "5NN", "TU", NULL };
  for (const char *const *p = PRE; *p; p++) {
    const gsize m = strlen(*p);
    if (n > m && strncmp(t, *p, m) == 0) {
      const char k = kind(t + m);
      if (k == K_C || k == K_P) {
        g_strlcpy(out[0], *p, sizeof out[0]);
        g_strlcpy(out[1], t + m, sizeof out[1]);
        return 2;
      }
    }
  }
  for (const char *const *s = SUF; *s; s++) {
    const gsize m = strlen(*s);
    if (n > m && strcmp(t + n - m, *s) == 0) {
      char rest[SKIM_CALLEV_MAXCH + 1];
      memcpy(rest, t, n - m);
      rest[n - m] = '\0';
      if (kind(rest) == K_C) {
        g_strlcpy(out[0], rest, sizeof out[0]);
        g_strlcpy(out[1], *s, sizeof out[1]);
        return 2;
      }
    }
  }
  if ((strncmp(t, "5NN", 3) == 0 || strncmp(t, "ENN", 3) == 0) && n > 3 &&
      all_digits(t + 3, G_MAXSIZE)) {
    memcpy(out[0], t, 3);
    out[0][3] = '\0';
    g_strlcpy(out[1], t + 3, sizeof out[1]);
    return 2;
  }
  g_strlcpy(out[0], t, sizeof out[0]);
  return 1;
}

/* t[0..n) = (CQ)+ then DE or nothing, longer than a lone "CQ": the CQ run the
 * decoder glued into one word ("CQCQCQDE", "CQDE") — a marker */
static gboolean cq_run(const char *t, gsize n) {
  gsize i = 0, c = 0;
  while (i + 2 <= n && t[i] == 'C' && t[i + 1] == 'Q') { i += 2; c++; }
  if (!c) { return FALSE; }
  if (i + 2 == n && t[i] == 'D' && t[i + 1] == 'E') { i += 2; }
  return i == n && n > 2;
}

/* the piece's tokens (ev.py tokens); a FIX'd whole word is one token;
 * glue (CW): a glued CQ run is a marker, and one or "DE" before a call is
 * taken off it ("CQCQDEEA1EYL", "DEEA1EYL") */
static guint tokens(const Piece *p, Token *out, gboolean glue) {
  const SkimCallevWord *w = p->w->w;
  char raw[SKIM_CALLEV_MAXCH + 1];
  const guint len = p->b + 1 - p->a;
  memcpy(raw, w->text + p->a, len);
  raw[len] = '\0';
  if (strcmp(p->text, raw) != 0) {
    g_strlcpy(out[0].tok, p->text, sizeof out[0].tok);
    g_strlcpy(out[0].raw, raw, sizeof out[0].raw);
    out[0].k = kind(p->text);
    out[0].a = p->a;
    out[0].b = p->b;
    return 1;
  }
  if (glue) {
    if (cq_run(raw, len)) {
      g_strlcpy(out[0].tok, raw, sizeof out[0].tok);
      g_strlcpy(out[0].raw, raw, sizeof out[0].raw);
      out[0].k = K_M;
      out[0].a = p->a;
      out[0].b = p->b;
      return 1;
    }
    for (guint m = len - 3; m >= 2 && m < len; m--) {
      const gboolean run = cq_run(raw, m), de = m == 2 && raw[0] == 'D' && raw[1] == 'E';
      if ((run || de) && kind(raw + m) == K_C) {
        memcpy(out[0].tok, raw, m);
        out[0].tok[m] = '\0';
        g_strlcpy(out[0].raw, out[0].tok, sizeof out[0].raw);
        out[0].k = run ? K_M : K_X;
        out[0].a = p->a;
        out[0].b = p->a + m - 1;
        g_strlcpy(out[1].tok, raw + m, sizeof out[1].tok);
        g_strlcpy(out[1].raw, raw + m, sizeof out[1].raw);
        out[1].k = K_C;
        out[1].a = p->a + m;
        out[1].b = p->b;
        return 2;
      }
    }
  }
  char parts[2][SKIM_CALLEV_MAXCH + 1];
  const guint np = split_text(raw, parts, w->nc != NC);
  guint i = p->a;
  for (guint j = 0; j < np; j++) {
    const guint m = (guint)strlen(parts[j]);
    g_strlcpy(out[j].tok, parts[j], sizeof out[j].tok);
    g_strlcpy(out[j].raw, parts[j], sizeof out[j].raw);
    out[j].k = kind(parts[j]);
    out[j].a = i;
    out[j].b = i + m - 1;
    i += m;
  }
  return np;
}

/* edit distance; past a length difference of cap: cap + 1 (l2.py lev) */
static int lev(const char *a, const char *b) {
  const int cap = 3;
  const int la = (int)strlen(a), lb = (int)strlen(b);
  if (abs(la - lb) > cap) { return cap + 1; }
  int prev[SKIM_CALLEV_MAXCH + 2], cur[SKIM_CALLEV_MAXCH + 2];
  if (lb > SKIM_CALLEV_MAXCH) { return cap + 1; }
  for (int j = 0; j <= lb; j++) { prev[j] = j; }
  for (int i = 1; i <= la; i++) {
    cur[0] = i;
    for (int j = 1; j <= lb; j++) {
      const int s = prev[j - 1] + (a[i - 1] != b[j - 1]);
      cur[j] = MIN(MIN(prev[j] + 1, cur[j - 1] + 1), s);
    }
    memcpy(prev, cur, sizeof(int) * (lb + 1));
  }
  return prev[lb];
}

/* ---- the call evidence: groups of one call heard on one voice (l2.py) --------- */

typedef struct {
  float *rows;
  guint  n;
  gboolean rtty;                       /* DeepRTTY's rows: ITA2 code space   */
  GHashTable *memo;                    /* hypothesis → its score here        */
} Occ;

typedef struct {
  GPtrArray *hyps;                     /* char*: the candidates, as added    */
  GArray    *sum;                      /* double: summed log-likelihood      */
  GPtrArray *occ;                      /* Occ*                               */
  GArray    *own;                      /* double: each occurrence's reading  */
  char       best[SKIM_CALLEV_MAXCH + 1];
  double     p, margin, cons, last;
  int        voice, id, reads;
  char       sent[SKIM_CALLEV_MAXCH + 1];  /* the call last spotted from it  */
} Group;

static void occ_free(gpointer p) {
  Occ *o = p;
  g_free(o->rows);
  g_hash_table_unref(o->memo);
  g_free(o);
}

static Group *group_new(int id, int voice) {
  Group *g = g_new0(Group, 1);
  g->hyps = g_ptr_array_new_with_free_func(g_free);
  g->sum = g_array_new(FALSE, FALSE, sizeof(double));
  g->occ = g_ptr_array_new_with_free_func(occ_free);
  g->own = g_array_new(FALSE, FALSE, sizeof(double));
  g->id = id;
  g->voice = voice;
  return g;
}

static void group_free(gpointer p) {
  Group *g = p;
  g_ptr_array_unref(g->hyps);
  g_array_unref(g->sum);
  g_ptr_array_unref(g->occ);
  g_array_unref(g->own);
  g_free(g);
}

/* log P of h anywhere in the rows, the rest a filler (free-ends CTC) */
static double occ_score(Occ *o, const char *h, double pen) {
  gpointer v;
  if (g_hash_table_lookup_extended(o->memo, h, NULL, &v)) { return *(double *)v; }
  double *s = g_new(double, 1);
  *s = o->rtty ? skim_drtty_kws_score(o->rows, o->n, h, pen, 3.0)
              : skim_dcw4_kws_score(o->rows, o->n, h, pen);
  g_hash_table_insert(o->memo, g_strdup(h), s);
  return *s;
}

static double prior(const Knobs *K, const char *h) {
  if (skim_callsign_dict_has(h)) { return 0.0; }
  return skim_callsign_is_valid(h) ? K->prior_nonscp : K->prior_invalid;
}

static int hyp_index(const Group *g, const char *h) {
  for (guint i = 0; i < g->hyps->len; i++) {
    if (strcmp(g_ptr_array_index(g->hyps, i), h) == 0) { return (int)i; }
  }
  return -1;
}

/* takes rows */
static void group_add(Group *g, const Knobs *K, float *rows, guint n, GPtrArray *hyps, double t,
                      const char *raw, const char *fix) {
  if ((int)g->occ->len >= K->max_occ) {
    g_ptr_array_remove_index(g->occ, 0);
    g_array_remove_index(g->own, 0);
    for (guint i = 0; i < g->hyps->len; i++) {
      double s = 0;
      for (guint j = 0; j < g->occ->len; j++) {
        s += occ_score(g_ptr_array_index(g->occ, j), g_ptr_array_index(g->hyps, i), K->kws);
      }
      g_array_index(g->sum, double, i) = s;
    }
  }
  for (guint i = 0; i < hyps->len; i++) {
    const char *h = g_ptr_array_index(hyps, i);
    if (hyp_index(g, h) >= 0) { continue; }
    double s = 0;
    for (guint j = 0; j < g->occ->len; j++) { s += occ_score(g_ptr_array_index(g->occ, j), h, K->kws); }
    g_ptr_array_add(g->hyps, g_strdup(h));
    g_array_append_val(g->sum, s);
  }
  Occ *o = g_new0(Occ, 1);
  o->rows = rows;
  o->n = n;
  o->rtty = K->rtty;
  o->memo = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  for (guint i = 0; i < g->hyps->len; i++) {
    g_array_index(g->sum, double, i) += occ_score(o, g_ptr_array_index(g->hyps, i), K->kws);
  }
  g_ptr_array_add(g->occ, o);
  double own = 0.0;
  if (raw[0] || fix[0]) {
    own = -INFINITY;
    if (raw[0]) { own = MAX(own, occ_score(o, raw, K->kws)); }
    if (fix[0]) { own = MAX(own, occ_score(o, fix, K->kws)); }
  }
  g_array_append_val(g->own, own);
  g->reads++;
  g->last = t;
  /* the posterior over the candidates and "each read its own string" */
  double sown = 0;
  for (guint j = 0; j < g->own->len; j++) { sown += g_array_index(g->own, double, j); }
  const double z_other = K->rho * (sown - K->cons * g->occ->len);
  double zmax = -INFINITY;
  int bi = -1;
  guint nz = 0;
  double *z = g_new(double, g->hyps->len);
  for (guint i = 0; i < g->hyps->len; i++) {
    const double s = g_array_index(g->sum, double, i);
    if (!(s > -1e30)) { z[i] = NAN; continue; }
    z[i] = K->rho * s + prior(K, g_ptr_array_index(g->hyps, i));
    nz++;
    if (z[i] > zmax) { zmax = z[i]; bi = (int)i; }
  }
  if (!nz) { g_free(z); return; }
  const double m = MAX(zmax, z_other);
  double tot = exp(z_other - m), second = -INFINITY;
  for (guint i = 0; i < g->hyps->len; i++) {
    if (isnan(z[i])) { continue; }
    tot += exp(z[i] - m);
    if ((int)i != bi && z[i] > second) { second = z[i]; }
  }
  g_strlcpy(g->best, g_ptr_array_index(g->hyps, bi), sizeof g->best);
  g->p = exp(z[bi] - m) / tot;
  g->margin = nz > 1 ? z[bi] - second : 30.0;   /* over the runner-up */
  g->cons = g_array_index(g->sum, double, bi) - sown;
  g_free(z);
}

static double pcal(const Knobs *K, const Group *g) {
  const double sc = skim_callsign_dict_has(g->best) ? 1.0 : 0.0;
  const double m = CLAMP(g->margin, -5.0, 30.0) / 10.0;
  const double ln = log(MAX(g->reads, 1));
  const double *w = K->pcal;
  const double z = w[0] + w[1] * sc + w[2] * (1 - sc) * m + w[3] * sc * m +
                   w[4] * (1 - sc) * ln + w[5] * sc * ln;
  return 1.0 / (1.0 + exp(-z));
}

static gboolean known(const Knobs *K, const Group *g) {
  if (!g->best[0] || !skim_callsign_is_valid(g->best)) { return FALSE; }
  return g->p >= K->tau;
}

/* ---- tracks, voices, turns ----------------------------------------------------- */

typedef struct {
  double f, lvl;                       /* lvl NAN = none                     */
  int    n, id;
  double last;
  GArray *runner;                      /* double: times of runner evidence   */
} Voice;

typedef struct {
  GArray *own, *caller, *rtimes;       /* double                             */
  GArray *ment;                        /* double: named by another voice ("<call> DE <other>") */
  double  first;                       /* first read on the track (NAN: never) */
  int     reads;
  int     voice_of;                    /* −1 = none                          */
  double  spotted;                     /* −1 = never                         */
  double  cspotted;                    /* as a caller (callers on), −1 = never */
  gboolean superseded;
  Group  *tgroup;                      /* its last l2 group (not owned)      */
} CallInfo;

typedef struct {
  Voice   *v;
  char     kinds[64];
  double   t_end;
  GPtrArray *calls;                    /* char*                              */
  gboolean last_de;                    /* its last token was "DE"            */
} PrevTurn;

typedef struct {
  double     f, last;
  GPtrArray *voices;                   /* Voice*                             */
  Voice     *turn_v;                   /* the open turn's voice (NULL: none) */
  GArray    *turn;                     /* Piece                              */
  gboolean   has_prev;
  PrevTurn   prev;
  GHashTable *info;                    /* call → CallInfo                    */
  GPtrArray  *groups;                  /* Group*                             */
} Track;

struct _SkimCallev {
  Knobs  K;
  double pcal_own[6];                  /* skim_callev_set_knob's pcalN       */
  SkimCallevSpotFn fn;
  gpointer user;
  gboolean callers;                    /* skim_callev_set_callers            */
  GPtrArray *tracks;                   /* Track*                             */
  GPtrArray *recent;                   /* Word*: dedup of a word two slots took */
  double last_te, last_prune;
  GArray *spots;                       /* double: the band's spots' times (qso) */
  double first_te;                     /* the first word's (NAN: none yet)   */
};

static void voice_free(gpointer p) {
  Voice *v = p;
  g_array_unref(v->runner);
  g_free(v);
}

static void info_free(gpointer p) {
  CallInfo *c = p;
  g_array_unref(c->own);
  g_array_unref(c->caller);
  g_array_unref(c->rtimes);
  g_array_unref(c->ment);
  g_free(c);
}

static void turn_clear(GArray *turn) {
  for (guint i = 0; i < turn->len; i++) { word_unref(g_array_index(turn, Piece, i).w); }
  g_array_set_size(turn, 0);
}

static void track_free(gpointer p) {
  Track *t = p;
  turn_clear(t->turn);
  g_array_unref(t->turn);
  g_ptr_array_unref(t->voices);
  if (t->prev.calls) { g_ptr_array_unref(t->prev.calls); }
  g_hash_table_unref(t->info);
  g_ptr_array_unref(t->groups);
  g_free(t);
}

static Track *track_new(const Piece *w) {
  Track *t = g_new0(Track, 1);
  t->f = w->f;
  t->last = w->t1;
  t->voices = g_ptr_array_new_with_free_func(voice_free);
  t->turn = g_array_new(FALSE, FALSE, sizeof(Piece));
  t->info = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, info_free);
  t->groups = g_ptr_array_new_with_free_func(group_free);
  return t;
}

static CallInfo *info_of(Track *t, const char *call) {
  CallInfo *c = g_hash_table_lookup(t->info, call);
  if (!c) {
    c = g_new0(CallInfo, 1);
    c->own = g_array_new(FALSE, FALSE, sizeof(double));
    c->caller = g_array_new(FALSE, FALSE, sizeof(double));
    c->rtimes = g_array_new(FALSE, FALSE, sizeof(double));
    c->ment = g_array_new(FALSE, FALSE, sizeof(double));
    c->first = NAN;
    c->voice_of = -1;
    c->spotted = -1;
    c->cspotted = -1;
    g_hash_table_insert(t->info, g_strdup(call), c);
  }
  return c;
}

static void push_t(GArray *a, double t) { g_array_append_val(a, t); }

static guint count_within(const GArray *a, double now, double win) {
  guint n = 0;
  for (guint i = 0; i < a->len; i++) { if (now - g_array_index(a, double, i) <= win) { n++; } }
  return n;
}

static double voice_dist(const Voice *v, const Piece *w, const Knobs *K) {
  double d = ((w->f - v->f) / K->vf) * ((w->f - v->f) / K->vf);
  if (isfinite(w->lvl) && isfinite(v->lvl)) { d += ((w->lvl - v->lvl) / K->vl) * ((w->lvl - v->lvl) / K->vl); }
  return d;
}

static void voice_add(Voice *v, const Piece *w) {
  const double a = v->n > 2 ? 0.3 : 0.5;
  v->f += a * (w->f - v->f);
  if (isfinite(w->lvl)) { v->lvl = isfinite(v->lvl) ? v->lvl + a * (w->lvl - v->lvl) : w->lvl; }
  v->n++;
  v->last = w->t1;
}

static double lvl_diff(const Voice *a, const Voice *b) {
  return isfinite(a->lvl) && isfinite(b->lvl) ? fabs(a->lvl - b->lvl) : 0.0;
}

static gboolean compat(const Voice *a, const Voice *b, const Knobs *K) {
  if (a == b) { return TRUE; }
  return fabs(a->f - b->f) <= K->link_df && lvl_diff(a, b) <= K->link_dl;
}

static gboolean other(const Voice *a, const Voice *b, const Knobs *K) {
  if (a == b) { return FALSE; }
  return fabs(a->f - b->f) > K->other_df || lvl_diff(a, b) > K->other_dl;
}

static Voice *voice_by_id(Track *t, int id) {
  for (guint i = 0; i < t->voices->len; i++) {
    Voice *v = g_ptr_array_index(t->voices, i);
    if (v->id == id) { return v; }
  }
  return NULL;
}

/* One call-like token heard on a voice: its group, updated (l2.py hear). */
static Group *hear(Track *t, const Knobs *K, const char *raw, const char *fix, float *rows,
                   guint n, int voice, double tm) {
  const char *key = fix[0] ? fix : raw;
  Group *g = NULL;
  for (guint i = 0; i < t->groups->len; i++) {
    Group *x = g_ptr_array_index(t->groups, i);
    const int lim = strlen(x->best) <= 4 ? K->join_short : 2;
    if (x->voice == voice && x->best[0] && tm - x->last < 600 &&
        (lev(x->best, key) <= lim || (raw[0] && lev(x->best, raw) <= lim))) {
      g = x;
      break;
    }
  }
  if (!g) {
    int id = 0;
    for (guint i = 0; i < t->groups->len; i++) { id = MAX(id, ((Group *)g_ptr_array_index(t->groups, i))->id + 1); }
    g = group_new(id, voice);
    g_ptr_array_add(t->groups, g);
  }
  GPtrArray *hyps = g_ptr_array_new();
  char near[64][SKIM_CALLSIGN_NEAR_LEN];
  const guint nn = MIN((guint)K->near_n, 64u);
#define ADD_HYP(s)                                                                   \
  do {                                                                               \
    const char *s_ = (s);                                                            \
    gboolean dup_ = !s_[0];                                                          \
    for (guint q_ = 0; !dup_ && q_ < hyps->len; q_++) {                              \
      dup_ = strcmp(g_ptr_array_index(hyps, q_), s_) == 0;                           \
    }                                                                                \
    if (!dup_) { g_ptr_array_add(hyps, (gpointer)s_); }                              \
  } while (0)
  ADD_HYP(raw);
  if (fix[0]) { ADD_HYP(fix); }
  guint k1 = skim_callsign_dict_near(key, near, nn);
  for (guint i = 0; i < k1; i++) { ADD_HYP(near[i]); }
  char near2[64][SKIM_CALLSIGN_NEAR_LEN];
  if (strcmp(raw, key) != 0) {
    const guint k2 = skim_callsign_dict_near(raw, near2, nn);
    for (guint i = 0; i < k2; i++) { ADD_HYP(near2[i]); }
  }
  /* RTTY: a lost shift leaves "JAQABC" for JA1ABC — the dictionary's calls
   * near the reading's other-shift forms are candidates too */
  char alt[8][16], near3[8][4][SKIM_CALLSIGN_NEAR_LEN];
  if (K->rtty) {
    const guint na = skim_drtty_other_shift(raw, alt, 8);
    for (guint a = 0; a < na; a++) {
      const guint k3 = skim_callsign_dict_near(alt[a], near3[a], 4);
      for (guint i = 0; i < k3; i++) { ADD_HYP(near3[a][i]); }
    }
  }
#undef ADD_HYP
  group_add(g, K, rows, n, hyps, tm, raw, fix);
  g_ptr_array_unref(hyps);
  return g;
}

static void spot_out(SkimCallev *x, Track *t, const char *key, const char *call, Group *sg,
                     double now, const Piece *lastp, Voice *v) {
  SkimCallevSpot s;
  memset(&s, 0, sizeof s);
  if (sg) {
    if (sg->sent[0] && strcmp(sg->sent, call) != 0) {
      g_strlcpy(s.corr, sg->sent, sizeof s.corr);
      info_of(t, sg->sent)->superseded = TRUE;
    }
    g_strlcpy(sg->sent, call, sizeof sg->sent);
  }
  CallInfo *ki = info_of(t, key);
  Voice *vv = ki->voice_of >= 0 ? voice_by_id(t, ki->voice_of) : NULL;
  if (!vv) { vv = v; }
  const SkimCallevWord *w = lastp->w->w;
  s.t = now;                             /* unrounded: a printf rounds them */
  s.hz = vv->f;                          /* as the prototype's round() does */
  g_strlcpy(s.call, call, sizeof s.call);
  /* SNR in 500 Hz as the text path's spots and CW Skimmer's (the word's
   * window, wsnr); a bin's level over the floor read 7–9 dB above CW
   * Skimmer's on the same stations (2026-12-02, Dan: "nevidím slabé
   * signály") — only where a record has no wsnr */
  s.snr_db = isfinite(w->wsnr) ? w->wsnr
           : isfinite(lastp->lvl) && isfinite(w->flo) ? lastp->lvl - w->flo : 0.0;
  s.wpm = isfinite(w->dit) && w->dit > 0 ? rint(1200.0 / w->dit) : 0.0;
  if (x->K.qso) {                        /* the band's activity: its spots */
    guint d = 0;
    while (d < x->spots->len && now - g_array_index(x->spots, double, d) > x->K.q_win) { d++; }
    if (d) { g_array_remove_range(x->spots, 0, d); }
    g_array_append_val(x->spots, now);
  }
  if (x->fn) { x->fn(&s, x->user); }
}

/* How quiet the band is: 1 at q_lo spots or fewer in the last q_win s, 0 at
 * q_hi or more (a contest), 0 with qso off and for the first q_win s (no
 * count yet: a contest band is not quiet at the start) */
static double quiet_of(const SkimCallev *x, double now) {
  const Knobs *K = &x->K;
  if (!K->qso || K->q_hi <= K->q_lo || !(now - x->first_te >= K->q_win)) { return 0.0; }
  const double n = count_within(x->spots, now, K->q_win);
  return CLAMP((K->q_hi - n) / (K->q_hi - K->q_lo), 0.0, 1.0);
}

#define QSO_LATER_S 30.0               /* heard this much later: the caller  */

/* "<whom> DE <who>": +1 who runs this frequency (its own of late, not
 * more a caller), −1 whom does and who not (who called it), −2 no whom
 * named but another call ran the track in the last runner_window, 0 neither */
static gboolean runs_here(Track *t, const char *call, double now, const Knobs *K) {
  CallInfo *c = call ? g_hash_table_lookup(t->info, call) : NULL;
  if (!c) { return FALSE; }
  const guint no = count_within(c->own, now, K->caller_window);
  return no >= 1 && no >= K->own_ratio * count_within(c->caller, now, K->caller_window);
}

/* the call that runs this track of late, other than who (NULL: none) */
static const char *runner_call(Track *t, const char *who, double now, const Knobs *K) {
  const char *best = NULL;
  guint bn = 0;
  GHashTableIter it;
  gpointer hk, hv;
  g_hash_table_iter_init(&it, t->info);
  while (g_hash_table_iter_next(&it, &hk, &hv)) {
    if (lev(hk, who) <= 2 || !runs_here(t, hk, now, K)) { continue; }
    const guint n = count_within(((CallInfo *)hv)->own, now, K->runner_window);   /* of late */
    if (!n) { continue; }
    if (n > bn || (n == bn && best && strcmp(hk, best) < 0)) { best = hk; bn = n; }
  }
  return best;
}

static int qso_role(Track *t, const char *who, const char *whom, double now, const Knobs *K) {
  if (runs_here(t, who, now, K)) { return 1; }
  if (!whom) { return runner_call(t, who, now, K) ? -2 : 0; }   /* "DE <call>" where another runs */
  if (runs_here(t, whom, now, K)) { return -1; }
  /* neither has run here of late: the one heard on the frequency first holds
   * it — who came later called it ("ON5UK DE OZ7AEI" after ON5UK's CQs) */
  const CallInfo *a = g_hash_table_lookup(t->info, who), *b = g_hash_table_lookup(t->info, whom);
  if (b && isfinite(b->first) && now - b->first <= K->caller_window &&
      (!a || !isfinite(a->first) || a->first - b->first >= QSO_LATER_S)) {
    return -1;
  }
  return 0;
}

/* turns of its own a call was read in (its rtimes: one time a turn) */
static guint turns_within(const GArray *a, double now, double win) {
  guint n = 0;
  double last = NAN;
  for (guint i = 0; i < a->len; i++) {
    const double tt = g_array_index(a, double, i);
    if (now - tt <= win && tt != last) { n++; }
    last = tt;
  }
  return n;
}

/* the words of a QSO that say nothing about who sends (the turn is still
 * "calls only" with them): over, break, please, and the fragments of a call
 * v4 split ("SQ6 AN") — never a marker, TU, report */
static const char *const QSO_END[] = { "K", "KN", "BK", "AR", "SK", "PSE", "DE", NULL };

/* A caller heard (callers on): a call MASTER.SCP knows or read twice on
 * the track, valid, not this track's owner of late, once a respot window;
 * at its turn's voice (the owner's when the owner sent it). */
static void caller_out(SkimCallev *x, Track *t, const char *key, double now, const Piece *lastp,
                       Voice *v) {
  if (!x->callers || !x->fn) { return; }
  CallInfo *c = info_of(t, key);
  const Knobs *K = &x->K;
  if (!skim_callsign_is_valid(key) || (!skim_callsign_dict_has(key) && c->reads < 2)) { return; }
  if (count_within(c->own, now, K->caller_window) > 0) { return; }   /* it runs: the owner's path */
  if (c->cspotted >= 0 && now - c->cspotted < K->respot) { return; }
  c->cspotted = now;
  SkimCallevSpot s;
  memset(&s, 0, sizeof s);
  const SkimCallevWord *w = lastp->w->w;
  s.t = now;
  s.hz = v->f;
  g_strlcpy(s.call, key, sizeof s.call);
  s.snr_db = isfinite(w->wsnr) ? w->wsnr
           : isfinite(lastp->lvl) && isfinite(w->flo) ? lastp->lvl - w->flo : 0.0;
  s.wpm = isfinite(w->dit) && w->dit > 0 ? rint(1200.0 / w->dit) : 0.0;
  s.caller = TRUE;
  x->fn(&s, x->user);
}

void skim_callev_set_callers(SkimCallev *x, gboolean on) { x->callers = on; }

typedef struct {
  char key[SKIM_CALLEV_MAXCH + 1];
  char tok[SKIM_CALLEV_MAXCH + 1];
  char k;
} SeqEnt;

/* the turn ends: its roles, then the decisions (ev.py close_turn) */
/* SKIM_CALLEV_WHY=1: why a call heard in a turn was not spotted, one line a
 * decision to stderr (a diagnosis aid; nothing else changes) */
static int why_on = -1;
static void why(double now, const char *call, const char *r, guint a, guint b) {
  if (why_on < 0) { why_on = g_getenv("SKIM_CALLEV_WHY") != NULL; }
  if (why_on) { fprintf(stderr, "why %.1f %s %s %u %u\n", now, call, r, a, b); }
}

static void close_turn(SkimCallev *x, Track *t) {
  if (!t->turn_v) { return; }
  const Knobs *K = &x->K;
  Voice *v = t->turn_v;
  GArray *ws = t->turn;
  t->turn = g_array_new(FALSE, FALSE, sizeof(Piece));
  t->turn_v = NULL;
  double now = -INFINITY;
  for (guint i = 0; i < ws->len; i++) { now = MAX(now, g_array_index(ws, Piece, i).te); }
  const double qf = K->rtty ? 0.0 : quiet_of(x, now);
  const gboolean quiet = qf > 0.0;
  GArray *seq = g_array_new(FALSE, TRUE, sizeof(SeqEnt));
  for (guint i = 0; i < ws->len; i++) {
    const Piece *p = &g_array_index(ws, Piece, i);
    Token tk[2];
    const guint nt = tokens(p, tk, K->cq_glue && !K->rtty);
    for (guint j = 0; j < nt; j++) {
      SeqEnt e;
      memset(&e, 0, sizeof e);
      g_strlcpy(e.key, tk[j].tok, sizeof e.key);
      g_strlcpy(e.tok, tk[j].tok, sizeof e.tok);
      e.k = tk[j].k;
      if (quiet && (K->qso & QSO_CQX) && e.k == K_X && strlen(e.tok) > 2 && strncmp(e.tok, "CQ", 2) == 0) {
        e.k = K_M;                       /* "CQSKCC", "CQDX", "CQCQPOTA": a CQ */
      }
      if (e.k == K_C) {                  /* l2filter + fold: every call */
        guint n;                         /* no rows: an occurrence nothing fits */
        float *rows = span_rows(p->w->w, tk[j].a, tk[j].b, &n);
        const char *fix = strcmp(tk[j].tok, tk[j].raw) != 0 ? tk[j].tok : "";
        info_of(t, tk[j].tok)->tgroup = hear(t, K, tk[j].raw, fix, rows, n, v->id, p->t1);
      }
      g_array_append_val(seq, e);
    }
  }
  char kinds[64];
  guint nk = 0;
  for (guint i = 0; i < seq->len && nk < sizeof kinds - 1; i++) { kinds[nk++] = g_array_index(seq, SeqEnt, i).k; }
  kinds[nk] = '\0';
  const Piece *lastp = &g_array_index(ws, Piece, ws->len - 1);
  const double t_end = lastp->t1;
  if (why_on < 0) { why_on = g_getenv("SKIM_CALLEV_WHY") != NULL; }
  if (why_on) {
    fprintf(stderr, "turn %.1f %.1f v%d %s |", now, t->f, v->id, kinds);
    for (guint i = 0; i < seq->len; i++) { fprintf(stderr, " %s", g_array_index(seq, SeqEnt, i).tok); }
    fprintf(stderr, "\n");
  }
  const double t_first = g_array_index(ws, Piece, 0).t0;
  const char *first = NULL;
  for (guint i = 0; i < seq->len; i++) {
    SeqEnt *e = &g_array_index(seq, SeqEnt, i);
    if (e->k != K_C) { continue; }
    CallInfo *c = info_of(t, e->tok);
    c->reads++;
    if (isnan(c->first)) { c->first = t_end; }
    push_t(c->rtimes, t_end);
    if (!first) { first = e->tok; }
  }
  /* RTTY: "TU DE <call> QRZ?", "CQ TEST DE <call>": the call after DE sends
   * this turn — its owner, and the turn's first call (the one before TU is
   * the caller just worked); "DE <call>" opening a turn, "<call> DE <call2>"
   * and "599 52 52 DE <call2>": a caller. */
  const char *de_own = NULL;
  if (K->rtty) {
    for (guint i = 1; i < seq->len && !de_own; i++) {
      const SeqEnt *e = &g_array_index(seq, SeqEnt, i);
      if (e->k != K_C || strcmp(g_array_index(seq, SeqEnt, i - 1).tok, "DE") != 0) { continue; }
      const char k2 = i > 1 ? g_array_index(seq, SeqEnt, i - 2).k : 0;
      if (k2 == K_M || k2 == K_U) { de_own = e->tok; }
    }
    if (de_own) { first = de_own; }
  }
  const gboolean has_m = strchr(kinds, K_M) != NULL;
  gboolean only_c = TRUE;
  for (guint i = 0; kinds[i]; i++) { if (kinds[i] != K_C) { only_c = FALSE; } }
  /* a quiet band: "SQ6JAN SQ6JAN SQ6 AN K" is calls only too, and "<call>
   * DE <call2>" says who sends (call2: this voice) and whom it works (named) */
  int de_at = -1, first_c = -1;
  if (quiet) {
    gboolean cq = FALSE, bad = FALSE;
    for (guint i = 0; i < seq->len; i++) {
      const SeqEnt *e = &g_array_index(seq, SeqEnt, i);
      if (e->k == K_C) { cq = TRUE; if (first_c < 0) { first_c = (int)i; } }
      else if (!(e->k == K_X && (in_list(e->tok, QSO_END) || strlen(e->tok) <= 3))) { bad = TRUE; }
      if (de_at < 0 && i + 1 < seq->len && strcmp(e->tok, "DE") == 0 &&
          g_array_index(seq, SeqEnt, i + 1).k == K_C) {
        de_at = (int)i;
      }
    }
    if (cq && !bad && (K->qso & QSO_ONLY)) { only_c = TRUE; }
    if (!(K->qso & QSO_DE)) { de_at = -1; }
  }
  const char *sender = de_at >= 0 ? g_array_index(seq, SeqEnt, de_at + 1).tok : NULL;
  const char *addr = NULL;             /* "<addr> DE <sender>": whom it works */
  for (int i = de_at - 1; sender && i >= 0 && !addr; i--) {
    const SeqEnt *e = &g_array_index(seq, SeqEnt, i);
    if (e->k == K_C && lev(e->tok, sender) > 2) { addr = e->tok; }
  }
  /* "<call> DE" closing the turn before, "<call2>" opening this one */
  const char *paddr = NULL;
  if (quiet && (K->qso & QSO_PDE) && first_c >= 0 && t->has_prev && t->prev.last_de &&
      t->prev.calls->len && compat(t->prev.v, v, K) && t_first - t->prev.t_end <= K->link_gap) {
    paddr = g_ptr_array_index(t->prev.calls, t->prev.calls->len - 1);
  }
  for (guint i = 0; i < seq->len; i++) {
    SeqEnt *e = &g_array_index(seq, SeqEnt, i);
    if (e->k != K_C) { continue; }
    const char nxt = i + 1 < seq->len ? g_array_index(seq, SeqEnt, i + 1).k : 0;
    const char prv = i > 0 ? g_array_index(seq, SeqEnt, i - 1).k : 0;
    const char *prvt = i > 0 ? g_array_index(seq, SeqEnt, i - 1).tok : "";
    CallInfo *c = info_of(t, e->tok);
    if (K->rtty && strcmp(prvt, "DE") == 0) {
      if (de_own && strcmp(e->tok, de_own) == 0) {
        push_t(c->own, t_end);         /* "TU DE <call>": its own */
        c->voice_of = v->id;
        push_t(v->runner, t_end);
      } else {
        push_t(c->caller, t_end);      /* "<call> DE <call2>": a caller */
      }
      continue;
    }
    /* quiet: "<addr> DE <call>" — who calls whom: the frequency's owner of
     * late is the one that runs; the other one called it (a pileup's caller
     * says it as well as a QSO's partner). Neither known: whom is named,
     * who goes on to the rules below. */
    const char *who = NULL, *whom = NULL;
    if (sender && (int)i > de_at && lev(e->tok, sender) <= 2) {
      who = e->tok;
      whom = addr;
      if (!whom && de_at == 0 && t->has_prev && t->prev.calls->len &&
          t_first - t->prev.t_end <= K->link_gap) {   /* "… ON5UK ON5UK" | "DE OZ7AEI K" */
        const char *pc = g_ptr_array_index(t->prev.calls, t->prev.calls->len - 1);
        if (lev(pc, who) > 2) { whom = pc; }
      }
    }
    else if (paddr && (int)i == first_c && lev(e->tok, paddr) > 2) { who = e->tok; whom = paddr; }
    if (who) {
      const int r = qso_role(t, who, whom, now, K);
      if (whom) { push_t(info_of(t, whom)->ment, t_end); }
      if (r > 0) {
        push_t(c->own, t_end);         /* it runs: its own */
        c->voice_of = v->id;
        push_t(v->runner, t_end);
        continue;
      }
      if (r == -1) {
        push_t(c->caller, t_end);      /* it called the one that runs */
        caller_out(x, t, e->key, now, lastp, v);
        continue;
      }
      if (r == -2) { continue; }       /* another runs here: not its own (nor surely a caller) */
                                       /* neither known: the rules below */
    }
    if (nxt == K_P || strcmp(prvt, "R") == 0 || strcmp(prvt, "RR") == 0) {
      push_t(c->caller, t_end);        /* "<call> 5NN", "R <call>": a caller */
      push_t(v->runner, t_end);
      caller_out(x, t, e->key, now, lastp, v);
    } else if (has_m && first && strcmp(e->tok, first) != 0 && lev(e->tok, first) > 2) {
      why(now, e->tok, "glued", 0, 0); /* "TEST <runner> <caller>": glued on   */
    } else if (has_m || prv == K_U) {  /* "TEST <call>", "<call> TEST", "TU <call>" */
      push_t(c->own, t_end);
      c->voice_of = v->id;
      push_t(v->runner, t_end);
    } else if (only_c && t->has_prev && other(t->prev.v, v, K) && t->prev.kinds[0] &&
               strchr("MUC", t->prev.kinds[strlen(t->prev.kinds) - 1]) &&
               t_first - t->prev.t_end <= K->link_gap) {
      push_t(c->caller, t_end);        /* a bare call answering another voice */
      caller_out(x, t, e->key, now, lastp, v);
    } else if (only_c && t->has_prev && compat(t->prev.v, v, K) && strchr(t->prev.kinds, K_M) &&
               t_first - t->prev.t_end <= K->link_gap) {
      push_t(c->own, t_end);           /* "CQ TEST" … "<call> <call>"        */
      c->voice_of = v->id;
      push_t(v->runner, t_end);
    }
  }
  /* a marker turn right after a compatible voice's bare calls: its own */
  gboolean any_c = strchr(kinds, K_C) != NULL;
  gboolean prev_only_c = TRUE;
  if (t->has_prev) { for (guint i = 0; t->prev.kinds[i]; i++) { if (t->prev.kinds[i] != K_C) { prev_only_c = FALSE; } } }
  if (has_m && !any_c && t->has_prev && compat(t->prev.v, v, K) &&
      t_first - t->prev.t_end <= K->link_gap && prev_only_c) {
    for (guint i = 0; i < t->prev.calls->len; i++) {
      const char *key = g_ptr_array_index(t->prev.calls, i);
      CallInfo *c = info_of(t, key);
      push_t(c->own, t_end);
      c->voice_of = t->prev.v->id;
      SeqEnt e;
      memset(&e, 0, sizeof e);
      g_strlcpy(e.key, key, sizeof e.key);
      g_strlcpy(e.tok, key, sizeof e.tok);
      e.k = K_C;
      g_array_append_val(seq, e);
    }
  }
  /* this turn is the next one's previous */
  GPtrArray *calls = g_ptr_array_new_with_free_func(g_free);
  for (guint i = 0; i < seq->len; i++) {
    SeqEnt *e = &g_array_index(seq, SeqEnt, i);
    if (e->k == K_C) { g_ptr_array_add(calls, g_strdup(e->key)); }
  }
  if (t->prev.calls) { g_ptr_array_unref(t->prev.calls); }
  t->has_prev = TRUE;
  t->prev.v = v;
  g_strlcpy(t->prev.kinds, kinds, sizeof t->prev.kinds);
  t->prev.t_end = t_end;
  t->prev.calls = calls;
  t->prev.last_de = seq->len && strcmp(g_array_index(seq, SeqEnt, seq->len - 1).tok, "DE") == 0;
  /* the decisions: the track's runner first */
  Voice *runner = NULL;
  guint rbest = 0;
  for (guint i = 0; i < t->voices->len; i++) {
    Voice *vx = g_ptr_array_index(t->voices, i);
    const guint r = t_end - vx->last > K->voice_live ? 0 : count_within(vx->runner, t_end, K->runner_window);
    if (!runner || r > rbest) { runner = vx; rbest = r; }
  }
  GHashTable *done = g_hash_table_new(g_str_hash, g_str_equal);
  for (guint i = 0; i < seq->len; i++) {
    SeqEnt *e = &g_array_index(seq, SeqEnt, i);
    if (e->k != K_C || g_hash_table_contains(done, e->key)) { continue; }
    g_hash_table_add(done, e->key);
    const char *key = e->key;
    CallInfo *ki = info_of(t, key);
    guint nown = 0, ncal = 0;
    double omin = INFINITY, omax = -INFINITY;
    for (guint j = 0; j < ki->own->len; j++) {
      const double tt = g_array_index(ki->own, double, j);
      if (now - tt <= K->caller_window) { nown++; omin = MIN(omin, tt); omax = MAX(omax, tt); }
    }
    ncal = count_within(ki->caller, now, K->caller_window);
    if ((int)nown < K->own_need || nown < K->own_ratio * ncal) { why(now, key, "own", nown, ncal); continue; }
    if (K->persist > 0 && omax - omin < K->persist) {
      gboolean busy = FALSE;
      GHashTableIter it;
      gpointer hk, hv;
      g_hash_table_iter_init(&it, t->info);
      while (!busy && g_hash_table_iter_next(&it, &hk, &hv)) {
        if (strcmp(hk, key) == 0) { continue; }
        busy = count_within(((CallInfo *)hv)->caller, now, K->busy_s) > 0;
      }
      if (busy) { why(now, key, "busy", nown, ncal); continue; }          /* a pileup: one cycle may be a caller */
      if (K->dom) {
        const guint mine = count_within(ki->rtimes, now, K->dom_s);
        gboolean dom = FALSE;
        g_hash_table_iter_init(&it, t->info);
        while (!dom && g_hash_table_iter_next(&it, &hk, &hv)) {
          if (strcmp(hk, key) == 0 || !skim_callsign_dict_has(hk) || lev(hk, key) <= 2) { continue; }
          dom = count_within(((CallInfo *)hv)->rtimes, now, K->dom_s) >= MAX((double)K->dom, K->dom_ratio * mine);
        }
        if (dom) { why(now, key, "dom", nown, ncal); continue; }         /* another call runs this frequency   */
      }
    }
    char call[SKIM_CALLEV_MAXCH + 1];
    g_strlcpy(call, key, sizeof call);
    Group *g = ki->tgroup;
    if (skim_callsign_dict_has(call)) {
      if (g && g->best[0] && strcmp(g->best, call) != 0 && known(K, g) &&
          skim_callsign_dict_has(g->best)) {
        g_strlcpy(call, g->best, sizeof call);   /* its voice keeps sending another */
      } else if (K->scp_tau > 0 && g && ki->reads <= K->scp_n &&
                 !(strcmp(g->best, call) == 0 && pcal(K, g) >= K->scp_tau)) {
        why(now, key, "once", ki->reads, 0); continue;                      /* read once and not clearly          */
      }
    } else {
      /* a call MASTER.SCP does not know: P ≥ tau — on a quiet band down to
       * tau_q when read in q_turns turns of its own or named by its partner */
      gboolean ok = g && known(K, g);
      /* "DE<call>" glued reads as a German call, and a DE… call is rare on
       * the air (Germany gives DE numbers to listeners): not on the lower proof */
      if (!ok && quiet && (K->qso & QSO_TAU) && g && g->best[0] && skim_callsign_is_valid(g->best) &&
          strncmp(g->best, "DE", 2) != 0 &&
          g->p >= K->tau - qf * (K->tau - K->tau_q)) {
        CallInfo *bi = info_of(t, g->best);
        const guint nt = MAX(turns_within(ki->rtimes, now, K->caller_window),
                             turns_within(bi->rtimes, now, K->caller_window));
        const guint nm = count_within(ki->ment, now, K->caller_window) +
                         (bi != ki ? count_within(bi->ment, now, K->caller_window) : 0);
        ok = (int)nt >= K->q_turns || nm > 0;
        if (ok) { why(now, g->best, "qtau", nt, nm * 1000 + (guint)(100 * g->p)); }   /* not a refusal */
      }
      if (!ok) { why(now, key, "unknown", ki->reads, g ? (guint)(100 * g->p) : 999); continue; }
      if (strcmp(g->best, call) != 0) {
        if (!skim_callsign_dict_has(g->best) && !(quiet && (K->qso & QSO_TAU))) { why(now, key, "best-nodict", ki->reads, 0); continue; }
        g_strlcpy(call, g->best, sizeof call);
      }
    }
    {                                  /* a look-alike read more on the track */
      CallInfo *ci = g_hash_table_lookup(t->info, call);
      const int mine = MAX(ci ? ci->reads : 0, 1);
      gboolean near = FALSE;
      GHashTableIter it;
      gpointer hk, hv;
      g_hash_table_iter_init(&it, t->info);
      while (!near && g_hash_table_iter_next(&it, &hk, &hv)) {
        const int n2 = ((CallInfo *)hv)->reads;
        near = strcmp(hk, call) != 0 && n2 >= K->near_min && n2 >= K->near_ratio * mine &&
               lev(call, hk) <= 2;
      }
      if (near) { why(now, call, "near", ki->reads, 0); continue; }
    }
    if (runner && rbest >= 2 && ki->voice_of != runner->id) {
      Voice *kv = ki->voice_of >= 0 ? voice_by_id(t, ki->voice_of) : NULL;
      if (!kv) { kv = runner; }
      const guint r = t_end - kv->last > K->voice_live ? 0 : count_within(kv->runner, t_end, K->runner_window);
      if (r < rbest) { why(now, call, "runner", r, rbest); continue; }     /* not the track's runner             */
    }
    CallInfo *ci = info_of(t, call);
    if (ci->superseded) { why(now, call, "superseded", 0, 0); continue; }  /* corrected on this track            */
    if (ci->spotted >= 0 && now - ci->spotted < K->respot) { continue; }
    ci->spotted = now;
    spot_out(x, t, key, call, g, now, lastp, v);
  }
  g_hash_table_unref(done);
  g_array_unref(seq);
  turn_clear(ws);
  g_array_unref(ws);
}

/* forget what no rule can use any more (the prototype keeps it all; every
 * window it reads is ≤ 600 s) */
static void track_prune(Track *t, double now) {
  GHashTableIter it;
  gpointer hv;
  g_hash_table_iter_init(&it, t->info);
  while (g_hash_table_iter_next(&it, NULL, &hv)) {
    CallInfo *c = hv;
    GArray *a[4] = { c->own, c->caller, c->rtimes, c->ment };
    for (int k = 0; k < 4; k++) {
      guint d = 0;
      while (d < a[k]->len && now - g_array_index(a[k], double, d) > 900.0) { d++; }
      if (d) { g_array_remove_range(a[k], 0, d); }
    }
  }
  for (guint i = 0; i < t->groups->len;) {
    Group *g = g_ptr_array_index(t->groups, i);
    if (now - g->last > 900.0) {
      g_hash_table_iter_init(&it, t->info);
      while (g_hash_table_iter_next(&it, NULL, &hv)) {
        if (((CallInfo *)hv)->tgroup == g) { ((CallInfo *)hv)->tgroup = NULL; }
      }
      g_ptr_array_remove_index(t->groups, i);
    } else {
      i++;
    }
  }
  for (guint i = 0; i < t->voices->len; i++) {
    Voice *v = g_ptr_array_index(t->voices, i);
    guint d = 0;
    while (d < v->runner->len && now - g_array_index(v->runner, double, d) > 900.0) { d++; }
    if (d) { g_array_remove_range(v->runner, 0, d); }
  }
}

static SkimCallev *callev_new(Knobs K, SkimCallevSpotFn fn, gpointer user) {
  SkimCallev *x = g_new0(SkimCallev, 1);
  x->K = K;
  x->fn = fn;
  x->user = user;
  x->tracks = g_ptr_array_new_with_free_func(track_free);
  x->recent = g_ptr_array_new_with_free_func((GDestroyNotify)word_unref);
  x->spots = g_array_new(FALSE, FALSE, sizeof(double));
  x->first_te = NAN;
  return x;
}

SkimCallev *skim_callev_new(SkimCallevPreset preset, SkimCallevSpotFn fn, gpointer user) {
  return callev_new(preset_knobs(preset), fn, user);
}

SkimCallev *skim_callev_new_rtty(SkimCallevPreset preset, SkimCallevSpotFn fn, gpointer user) {
  return callev_new(preset_knobs_rtty(preset), fn, user);
}

gboolean skim_callev_set_knob(SkimCallev *x, const char *name, double v) {
  Knobs *K = &x->K;
#define D(f) if (strcmp(name, #f) == 0) { K->f = v; return TRUE; }
#define I(f) if (strcmp(name, #f) == 0) { K->f = (int)v; return TRUE; }
  D(track_hz) D(track_ttl) D(vf) D(vl) D(vmax) D(turn_gap) D(caller_window) D(own_ratio)
  D(link_gap) D(link_df) D(link_dl) D(other_df) D(other_dl) D(respot) D(voice_live)
  D(runner_window) I(own_need) I(near_min) D(near_ratio) D(persist) D(busy_s) I(dom)
  D(dom_ratio) D(dom_s) D(scp_tau) I(scp_n) D(rho) D(prior_nonscp) D(prior_invalid) D(tau)
  D(cons) D(kws) D(cut_df) D(cut_dl) I(max_occ) I(near_n) I(join_short) I(turn_own) I(cq_glue) D(turn_lag)
  I(qso) D(q_lo) D(q_hi) D(q_win) D(tau_q) I(q_turns)
#undef D
#undef I
  if (g_str_has_prefix(name, "pcal") && name[4] >= '0' && name[4] <= '5' && !name[5]) {
    if (K->pcal != x->pcal_own) {
      memcpy(x->pcal_own, K->pcal, sizeof x->pcal_own);
      K->pcal = x->pcal_own;
    }
    x->pcal_own[name[4] - '0'] = v;
    return TRUE;
  }
  return FALSE;
}

void skim_callev_free(SkimCallev *x) {
  if (!x) { return; }
  g_ptr_array_unref(x->tracks);
  g_ptr_array_unref(x->recent);
  g_array_unref(x->spots);
  g_free(x);
}

/* see skim_callev_tick */
#define TICK_LATE_S 12.0

static void feed_piece(SkimCallev *x, const Piece *w) {
  const Knobs *K = &x->K;
  /* turns no word can join any more, tracks gone quiet */
  const double lag = K->turn_own ? (K->turn_lag > 0 ? K->turn_lag : TICK_LATE_S) : 0.0;
  for (guint i = 0; i < x->tracks->len; i++) {
    Track *t = g_ptr_array_index(x->tracks, i);
    if (t->turn_v && w->t0 - lag - g_array_index(t->turn, Piece, t->turn->len - 1).t1 > K->turn_gap) {
      close_turn(x, t);
    }
  }
  for (guint i = 0; i < x->tracks->len;) {
    Track *t = g_ptr_array_index(x->tracks, i);
    if (w->t0 - t->last > K->track_ttl) {
      close_turn(x, t);
      g_ptr_array_remove_index(x->tracks, i);
    } else {
      i++;
    }
  }
  Track *best = NULL;
  double bd = K->track_hz;
  for (guint i = 0; i < x->tracks->len; i++) {
    Track *t = g_ptr_array_index(x->tracks, i);
    const double d = fabs(w->f - t->f);
    if (d <= bd) { best = t; bd = d; }
  }
  if (!best) {
    best = track_new(w);
    g_ptr_array_add(x->tracks, best);
  }
  Track *t = best;
  if (K->turn_own && t->turn_v && w->t0 - g_array_index(t->turn, Piece, t->turn->len - 1).t1 > K->turn_gap) {
    close_turn(x, t);                  /* its own track: a gap in its own words */
  }
  t->f += 0.05 * (w->f - t->f);
  t->last = w->t1;
  Voice *vb = NULL;
  double vd = K->vmax;
  for (guint i = 0; i < t->voices->len; i++) {
    Voice *v = g_ptr_array_index(t->voices, i);
    const double d = voice_dist(v, w, K);
    if (d <= vd) { vb = v; vd = d; }
  }
  if (!vb) {
    vb = g_new0(Voice, 1);
    vb->f = w->f;
    vb->lvl = w->lvl;
    vb->n = 1;
    vb->last = w->t1;
    vb->id = t->voices->len ? ((Voice *)g_ptr_array_index(t->voices, t->voices->len - 1))->id + 1 : 0;
    vb->runner = g_array_new(FALSE, FALSE, sizeof(double));
    g_ptr_array_add(t->voices, vb);
  } else {
    voice_add(vb, w);
  }
  if (t->turn_v && t->turn_v != vb) { close_turn(x, t); }
  Piece p = *w;
  word_ref(p.w);
  t->turn_v = vb;
  g_array_append_val(t->turn, p);
}

typedef struct { Piece p; guint i; } Ord;

static int ord_cmp(const void *a, const void *b) {
  const Ord *x = a, *y = b;
  if (x->p.te != y->p.te) { return x->p.te < y->p.te ? -1 : 1; }
  if (x->p.t0 != y->p.t0) { return x->p.t0 < y->p.t0 ? -1 : 1; }
  return (x->i > y->i) - (x->i < y->i);           /* stable */
}

void skim_callev_feed(SkimCallev *x, SkimCallevWord **in, guint n) {
  GArray *ps = g_array_new(FALSE, FALSE, sizeof(Ord));
  double te = x->last_te;
  for (guint k = 0; k < n; k++) { te = MAX(te, in[k]->te); }
  if (n && isnan(x->first_te)) { x->first_te = te; }
  skim_callev_tick(x, te);              /* what the clock alone closes first */
  for (guint k = 0; k < n; k++) {
    SkimCallevWord *w = in[k];
    te = MAX(te, w->te);
    /* the same word from two slots (a station between channels): keep one */
    const double f = word_f(w);
    gboolean dup = FALSE;
    for (guint i = 0; i < x->recent->len && !dup;) {
      Word *r = g_ptr_array_index(x->recent, i);
      if (w->te - r->w->te > 30.0) { g_ptr_array_remove_index(x->recent, i); continue; }
      dup = fabs(r->w->t0 - w->t0) < 0.5 && strcmp(r->w->text, w->text) == 0 &&
            fabs(word_f(r->w) - f) < 15;
      i++;
    }
    if (dup) { skim_callev_word_free(w); continue; }
    Word *wd = g_new0(Word, 1);
    wd->w = w;
    wd->ref = 1;
    for (guint i = 0; i < w->n; i++) { if (isfinite(w->cl[i]) || isfinite(w->co[i])) { wd->has_cl = TRUE; } }
    g_ptr_array_add(x->recent, wd);           /* the batch's reference */
    Piece pc[SKIM_CALLEV_MAXCH];
    const guint np = pieces(wd, pc, &x->K);
    for (guint i = 0; i < np; i++) {
      Ord o = { .p = pc[i], .i = ps->len };
      g_array_append_val(ps, o);
    }
  }
  /* the batch's pieces as the prototype orders them (te, then keyed) */
  qsort(ps->data, ps->len, sizeof(Ord), ord_cmp);
  for (guint i = 0; i < ps->len; i++) { feed_piece(x, &g_array_index(ps, Ord, i).p); }
  g_array_unref(ps);
  x->last_te = te;
  if (te - x->last_prune >= 60.0) {          /* now and then */
    for (guint i = 0; i < x->tracks->len; i++) { track_prune(g_ptr_array_index(x->tracks, i), te); }
    x->last_prune = te;
  }
}

/* A word reaches the extractor ≤ ~8 s after it was keyed (v4's windows: p99
 * 7 s on CQWW's dumps): a turn whose end is older than this plus the turn
 * gap can take no more words. The prototype closed a turn only when the next
 * word came; on a quiet band that waits, so the clock closes it too — at
 * every feed as well, so a live run and a dump's replay close it alike. */

void skim_callev_tick(SkimCallev *x, double now) {
  for (guint i = 0; i < x->tracks->len; i++) {
    Track *t = g_ptr_array_index(x->tracks, i);
    if (t->turn_v && now - TICK_LATE_S - g_array_index(t->turn, Piece, t->turn->len - 1).t1 > x->K.turn_gap) {
      close_turn(x, t);
    }
  }
}

void skim_callev_flush(SkimCallev *x) {
  for (guint i = 0; i < x->tracks->len; i++) { close_turn(x, g_ptr_array_index(x->tracks, i)); }
}
