/*
 * ionospotter-replay — offline decode of a recorded IQ sample (M3 A/B harness).
 *
 *   ionospotter-replay <file.cf32> [rate_hz] [center_hz]
 *   ionospotter-replay <file.wav | -> [rate_hz] [center_hz]
 *
 * A .wav is a 16-bit stereo I/Q recording as SDR software writes it (CW
 * Skimmer, SpectraVue): rate from the fmt chunk, start time and centre from
 * the SpectraVue `auxi` chunk. "-" reads WAV from stdin, and WAVs concatenated
 * there (`ssh host cat a.wav b.wav | ionospotter-replay -`) play as one stream —
 * a gap or overlap between their auxi start times is reported, not filled.
 * SKIM_REPLAY_CONJ=1 conjugates on input (an RF-inverted recording).
 * SKIM_REPLAY_IQ_SKEW=<samples> moves Q that far ahead of I (windowed-sinc
 * fractional delay) — for receivers whose two ADC channels do not sample at
 * the same instant: the image of every signal then mirrors around the
 * centre, coherent with it and the stronger the farther out (the CQWW 2012
 * recordings: +0.46 sample, image only 11 dB down at 35 kHz without it).
 *
 * Feeds a cf32 recording (float32 interleaved I/Q, true orientation — what
 * ionospotter-tci-probe dumps) through the full engine pipeline offline:
 * channelizer → CW decoders → callsign extractors → station tracker. Rate and
 * centre default from the <file>.meta sidecar the probe writes. Decodes land
 * in <file>.decodes.log stamped with STREAM time, so two runs of different
 * decoder versions over the same sample diff line by line; the run ends with
 * a station table and summary counters for quick before/after comparison.
 *
 * SKIM_REPLAY_HOLDS="t0-t1,t0-t1,…" (stream seconds) replays the operator's
 * own transmissions: the TX flag is raised over each interval exactly as the
 * TCI trx broadcast would, so the pipeline's TX hold (and its grace) runs
 * as it did live. Take the intervals from the "TX hold" lines of the live
 * log of the same session. SKIM_REPLAY_MUTE (same format) zeroes the IQ
 * over its intervals, to the sample — what sdr-for-linux puts on the wire
 * from key-down on (gh#17), so a SYNTHETIC over can be laid anywhere into a
 * recording: mute from the key, raise the flag a poll later.
 * SKIM_REPLAY_NOISE_DB=<X> (SKIM_REPLAY_NOISE_SEED) lifts the band's noise
 * floor X dB with white Gaussian noise: the floor is measured on the first
 * 2 s (the median sample power — a band is mostly noise), so every station
 * of the recording lands X dB weaker against it while CW Skimmer Server's
 * truth stays. The weak-signal bench of docs/CW-V3.md (noise shift).
 * SKIM_REPLAY_FROM / SKIM_REPLAY_TO (stream seconds) replay a slice only;
 * hold and mute times stay absolute.
 *
 * SKIM_REPLAY_FEED=new|old wires an RBN telnet feed (ephemeral port, no
 * clients) in and traces every line it would put on the wire ("feed:" on
 * stderr): "new" = the default feed policy (two hearings or MASTER.SCP,
 * 8 s settle), "old" = the score gate alone, sent at once. After the file
 * ends the replay feeds 10 s of silence, so calls still held get to settle.
 *
 * SKIM_REPLAY_SPOTS=<file> measures against a reference skimmer that spots
 * S&P answers too: the feed (default policy unless SKIM_REPLAY_FEED says
 * otherwise) runs with its CQ requirement dropped, and every line it puts
 * out is written as "<UTC ISO> <kHz> <call> <dB> <wpm> CQ|-" — UTC from the
 * recording's start time (WAV auxi chunk or the .meta start_unix).
 *
 * SKIM_REPLAY_RTTY_PAIRS=1 (CW) runs an RTTY pipeline beside the CW one on
 * the same IQ, as ionospotter does on a "cw,rtty" band, and the CW
 * pipeline drops the decodes on the pairs it copies (rtty_pairs.h — the
 * [decode] suppress_cw_on_rtty switch). Its output is the CW pipeline's,
 * plus how many decodes were dropped.
 *
 * SKIM_REPLAY_B=<file> replays a two-antenna pair (docs/PHASING.md): the
 * file is antenna A, this one antenna B (a [record] pair is found by itself:
 * A's .meta names B, pair_b:) (cf32 or WAV, the same rate and
 * centre, aligned to the sample — ionospotter-phase-bench measures the lag);
 * the band is phased, SKIM_REPLAY_PHASE=auto|mvdr|mrc|fixed|a|b picks the mode
 * (default mvdr; a and b = one antenna, with the meters running). The
 * station table gains each station's SNR_2500 on A and B and its gain, the
 * run ends with the phase meter's summary. Noise and mutes go to both.
 *
 * SKIM_REPLAY_BAND_OUT=<file.cf32> (a pair) writes the band's own IQ as
 * the product makes it for FT8/JS8/WSPR (with SKIM_REPLAY_BAND_OUT_WF=1: for
 * the waterfall and its sound) — the band-level
 * combination of A and B with the pipeline's coefficients (band_combine.h),
 * refreshed each stream second — and a .meta beside it:
 * ionospotter-ft8-replay on it against A's and B's files is the digital
 * modes' A / B / phased comparison (tools/phase-calls-bench.sh).
 *
 * SKIM_REPLAY_TAP=<file> / SKIM_REPLAY_ROWS=<file> write the feed-gate
 * learning logs (a decode tap and the gate's rows, gatelog.h) — with
 * SKIM_REPLAY_FEED set the rows carry the feed's events too.
 *
 * The same MASTER.SCP the app uses (~/.config/ionospotter/master.scp)
 * is loaded when present — keep it that way for honest A/B against the app.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include <glib.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "engine/band_combine.h"
#include "engine/pipeline.h"
#include "engine/rbn_feed.h"

#define BLK 2048                       /* frames per feed — the TCI block size */

/* SKIM_REPLAY_NOISE_DB: a seeded xorshift and Box-Muller, deterministic. */
static guint64 nz_s = 0x9E3779B97F4A7C15ull;
static double nz_u(void) {
  nz_s ^= nz_s << 13;
  nz_s ^= nz_s >> 7;
  nz_s ^= nz_s << 17;
  return ((nz_s >> 11) + 0.5) / 9007199254740992.0;
}
static int nz_fcmp(const void *a, const void *b) {
  const float x = *(const float *)a, y = *(const float *)b;
  return x < y ? -1 : x > y;
}

static guint64 g_fragments;
static GHashTable *g_stations;         /* call → SkimStation* (last state)     */

static void text_cb(double freq_hz, const char *text, gpointer user) {
  (void)freq_hz; (void)text; (void)user;
  g_fragments++;
}

static void station_cb(const SkimStation *st, gpointer user) {
  (void)user;
  SkimStation *copy = g_hash_table_lookup(g_stations, st->call);
  if (!copy) {
    copy = g_new0(SkimStation, 1);
    g_hash_table_insert(g_stations, g_strdup(st->call), copy);
  }
  *copy = *st;
}

static void gone_cb(const SkimStation *st, gpointer user) {
  (void)user;
  g_hash_table_remove(g_stations, st->call);
}

/* Pull "key: value" doubles out of the probe's .meta sidecar. */
static double meta_get(const char *path, const char *key) {
  char *body = NULL;
  double v = 0;
  if (g_file_get_contents(path, &body, NULL, NULL)) {
    char *hit = strstr(body, key);
    if (hit) { v = g_ascii_strtod(hit + strlen(key), NULL); }
    g_free(body);
  }
  return v;
}

/* ---- input: cf32 or WAV (file or stdin) -------------------------------- */

#define SKEW_K 32               /* fractional-delay half length, samples  */

typedef struct {
  FILE    *f;
  gboolean wav;
  gboolean conj;
  guint64  left;          /* WAV: bytes left in the current data chunk       */
  double   rate, center;
  double   start_unix;    /* first sample, UTC seconds; 0 = unknown          */
  guint64  frames;        /* frames read so far                              */
  gint16   s16[BLK * 2];
  double   skew;          /* Q ahead of I, samples; 0 = no correction        */
  float    skew_h[2 * SKEW_K + 1];
  float    skew_q[2 * SKEW_K];   /* Q history across blocks               */
  float    skew_i[SKEW_K];       /* I history (the filter's delay)         */
} Src;

static guint16 le16(const guint8 *b) { return (guint16)(b[0] | b[1] << 8); }
static guint32 le32(const guint8 *b) {
  return (guint32)b[0] | (guint32)b[1] << 8 | (guint32)b[2] << 16 |
         (guint32)b[3] << 24;
}

/* Windows SYSTEMTIME (8 little-endian WORDs, UTC) → Unix seconds. */
static double systemtime_unix(const guint8 *b) {
  GDateTime *dt = g_date_time_new_utc(le16(b), le16(b + 2), le16(b + 6),
                                      le16(b + 8), le16(b + 10), le16(b + 12));
  if (!dt) { return 0; }
  const double t = (double)g_date_time_to_unix(dt) + le16(b + 14) / 1000.0;
  g_date_time_unref(dt);
  return t;
}

static gboolean skip_bytes(FILE *f, guint64 n) {
  guint8 tmp[4096];
  while (n) {
    const size_t k = fread(tmp, 1, MIN(n, sizeof(tmp)), f);
    if (!k) { return FALSE; }
    n -= k;
  }
  return TRUE;
}

/* Parse one RIFF/WAVE header up to its data chunk. magic = the 4 bytes of
 * "RIFF" already read (NULL = read them). FALSE at a clean EOF or a header
 * this reader does not take (message on stderr then). */
static gboolean wav_header(Src *s, const guint8 *magic) {
  guint8 h[12];
  if (magic) {
    memcpy(h, magic, 4);
    if (fread(h + 4, 1, 8, s->f) != 8) { return FALSE; }
  } else if (fread(h, 1, 12, s->f) != 12) {
    return FALSE;
  }
  if (memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) {
    fprintf(stderr, "wav: not a RIFF/WAVE header\n");
    return FALSE;
  }
  double rate = 0, center = 0, start = 0;
  for (;;) {
    guint8 c[8];
    if (fread(c, 1, 8, s->f) != 8) { return FALSE; }
    const guint32 n = le32(c + 4);
    if (!memcmp(c, "data", 4)) {
      s->left = n;
      break;
    }
    guint8 *body = g_malloc(n + 1);
    if (fread(body, 1, n + (n & 1), s->f) != n + (n & 1)) {
      g_free(body);
      return FALSE;
    }
    if (!memcmp(c, "fmt ", 4) && n >= 16) {
      if (le16(body) != 1 || le16(body + 2) != 2 || le16(body + 14) != 16) {
        fprintf(stderr, "wav: need 16-bit PCM stereo I/Q (format %u, %u ch, "
                "%u bit)\n", le16(body), le16(body + 2), le16(body + 14));
        g_free(body);
        return FALSE;
      }
      rate = le32(body + 4);
    } else if (!memcmp(c, "auxi", 4) && n >= 36) {
      start  = systemtime_unix(body);
      center = le32(body + 32);
    }
    g_free(body);
  }
  if (rate <= 0) {
    fprintf(stderr, "wav: no fmt chunk before data\n");
    return FALSE;
  }
  if (!s->rate) {                      /* first file of the stream          */
    s->rate = rate;
    s->center = center;
    s->start_unix = start;
  } else {
    if (rate != s->rate || (center && fabs(center - s->center) > 0.5)) {
      fprintf(stderr, "wav: next file changes rate/centre (%.0f/%.0f)\n",
              rate, center);
      return FALSE;
    }
    const double expect = s->start_unix + (double)s->frames / s->rate;
    if (start && s->start_unix && fabs(start - expect) > 0.05) {
      fprintf(stderr, "wav: next file starts %+.3f s off the stream "
              "(at %.1f s) — not filled\n", start - expect,
              (double)s->frames / s->rate);
    }
  }
  return TRUE;
}

static double bessel_i0(double x) {
  double sum = 1, term = 1;
  for (int k = 1; k < 40; k++) {
    term *= (x / (2 * k)) * (x / (2 * k));
    sum += term;
  }
  return sum;
}

/* Kaiser-windowed sinc taps for Q(n + skew), unity DC gain. */
static void skew_init(Src *s, double skew) {
  s->skew = skew;
  const double beta = 8.0;
  double sum = 0;
  for (int k = -SKEW_K; k <= SKEW_K; k++) {
    const double x = k - skew;
    const double r = x / (SKEW_K + 1);
    const double w = r * r < 1 ? bessel_i0(beta * sqrt(1 - r * r)) / bessel_i0(beta) : 0;
    const double sn = fabs(x) < 1e-9 ? 1 : sin(G_PI * x) / (G_PI * x);
    s->skew_h[k + SKEW_K] = (float)(sn * w);
    sum += sn * w;
  }
  for (int k = 0; k <= 2 * SKEW_K; k++) { s->skew_h[k] /= (float)sum; }
}

/* Q resampled at n + skew; the stream comes out SKEW_K samples late. */
static void skew_apply(Src *s, float *buf, size_t n) {
  static float q[2 * SKEW_K + BLK], iv[SKEW_K + BLK];
  memcpy(q, s->skew_q, sizeof(s->skew_q));
  memcpy(iv, s->skew_i, sizeof(s->skew_i));
  for (size_t j = 0; j < n; j++) {
    q[2 * SKEW_K + j] = buf[2 * j + 1];
    iv[SKEW_K + j] = buf[2 * j];
  }
  for (size_t j = 0; j < n; j++) {
    float acc = 0;
    const float *qq = q + j;           /* q[K + j + k], k = -K..K           */
    for (int k = 0; k <= 2 * SKEW_K; k++) { acc += s->skew_h[k] * qq[k]; }
    buf[2 * j] = iv[j];
    buf[2 * j + 1] = acc;
  }
  memcpy(s->skew_q, q + n, sizeof(s->skew_q));
  memcpy(s->skew_i, iv + n, sizeof(s->skew_i));
}

static gboolean src_open(Src *s, const char *path) {
  memset(s, 0, sizeof(*s));
  const char *cj = g_getenv("SKIM_REPLAY_CONJ");
  s->conj = cj && cj[0] && strcmp(cj, "0");
  const char *sk = g_getenv("SKIM_REPLAY_IQ_SKEW");
  if (sk && sk[0]) { skew_init(s, g_ascii_strtod(sk, NULL)); }
  s->f = strcmp(path, "-") == 0 ? stdin : fopen(path, "rb");
  if (!s->f) { return FALSE; }
  guint8 m[4];
  if (fread(m, 1, 4, s->f) != 4) { return FALSE; }
  if (!memcmp(m, "RIFF", 4)) {
    s->wav = TRUE;
    return wav_header(s, m);
  }
  if (s->f == stdin) {
    fprintf(stderr, "stdin takes WAV only\n");
    return FALSE;
  }
  rewind(s->f);
  return TRUE;
}

/* Up to max frames as float I/Q; 0 at the end of the stream. */
static size_t src_read(Src *s, float *buf, size_t max) {
  size_t n;
  if (!s->wav) {
    n = fread(buf, 2 * sizeof(float), max, s->f);
  } else {
    while (s->left < 4) {              /* next concatenated file, or EOF    */
      if (s->left && !skip_bytes(s->f, s->left)) { return 0; }
      s->left = 0;
      guint8 m[4];
      if (fread(m, 1, 4, s->f) != 4 || !wav_header(s, m)) { return 0; }
    }
    n = fread(s->s16, 4, MIN(max, s->left / 4), s->f);
    s->left -= n * 4;
    for (size_t i = 0; i < 2 * n; i++) { buf[i] = s->s16[i] / 32768.0f; }
  }
  if (s->skew != 0) { skew_apply(s, buf, n); }
  if (s->conj) {
    for (size_t i = 0; i < n; i++) { buf[2 * i + 1] = -buf[2 * i + 1]; }
  }
  s->frames += n;
  return n;
}

/* Skip to frame `to` (a seek for cf32, read-and-drop for WAV/stdin). */
static void src_skip(Src *s, guint64 to) {
  if (!s->wav) {
    fseeko(s->f, (off_t)to * 2 * (off_t)sizeof(float), SEEK_SET);
    s->frames = to;
    return;
  }
  static float junk[BLK * 2];
  while (s->frames < to && src_read(s, junk, MIN(BLK, to - s->frames)) > 0) {}
}

/* ---- SKIM_REPLAY_SPOTS --------------------------------------------------- */

static FILE  *g_spots;
static double g_utc0;                  /* UTC of stream frame 0             */
static const Src *g_src;

static void feed_cb(const SkimStation *st, gpointer user) {
  (void)user;
  const double t = g_utc0 + (double)g_src->frames / g_src->rate;
  GDateTime *dt = g_date_time_new_from_unix_utc((gint64)t);
  char *ts = g_date_time_format(dt, "%Y-%m-%dT%H:%M:%SZ");
  fprintf(g_spots, "%s %.1f %s %.0f %.0f %s\n", ts, st->freq_hz / 1000.0,
          st->call, st->snr_db, st->speed, st->cq ? "CQ" : "-");
  g_free(ts);
  g_date_time_unref(dt);
}

/* SKIM_REPLAY_HOLDS → [t0, t1) pairs in stream seconds. */
static GArray *holds_parse(const char *spec) {
  GArray *a = g_array_new(FALSE, FALSE, sizeof(double));
  if (!spec || !spec[0]) { return a; }
  char **parts = g_strsplit(spec, ",", -1);
  for (char **q = parts; *q; q++) {
    char *dash = strchr(*q, '-');
    if (!dash) { continue; }
    const double t0 = g_ascii_strtod(*q, NULL);
    const double t1 = g_ascii_strtod(dash + 1, NULL);
    if (t1 > t0) { g_array_append_val(a, t0); g_array_append_val(a, t1); }
  }
  g_strfreev(parts);
  return a;
}

static gboolean holds_tx_at(const GArray *a, double t) {
  for (guint i = 0; i + 1 < a->len; i += 2) {
    if (t >= g_array_index(a, double, i) && t < g_array_index(a, double, i + 1)) {
      return TRUE;
    }
  }
  return FALSE;
}

static int by_freq(gconstpointer a, gconstpointer b) {
  const SkimStation *sa = *(const SkimStation *const *)a;
  const SkimStation *sb = *(const SkimStation *const *)b;
  return (sa->freq_hz > sb->freq_hz) - (sa->freq_hz < sb->freq_hz);
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: ionospotter-replay <file.cf32 | file.wav | -> "
            "[rate_hz] [center_hz]\n");
    return 2;
  }
  const char *path = argv[1];

  static Src src;
  if (!src_open(&src, path)) {
    fprintf(stderr, "cannot open %s\n", path);
    return 2;
  }
  g_src = &src;
  char *meta = g_strdup_printf("%s.meta", path);
  double rate   = argc > 2 ? g_ascii_strtod(argv[2], NULL)
                : src.wav  ? src.rate : meta_get(meta, "rate_hz:");
  double center = argc > 3 ? g_ascii_strtod(argv[3], NULL)
                : src.wav  ? src.center : meta_get(meta, "center_hz:");
  if (!src.wav) {
    src.rate = rate;
    src.start_unix = meta_get(meta, "start_unix:");
  }
  g_free(meta);
  if (rate <= 0 || center <= 0) {
    fprintf(stderr, "no rate/centre — need the .meta sidecar, a WAV auxi "
            "chunk or CLI args\n");
    return 2;
  }

  char *dict = g_build_filename(g_get_user_config_dir(), "ionospotter",
                                "master.scp", NULL);
  /* stdin: the log goes beside SKIM_REPLAY_SPOTS, so parallel runs part */
  const char *spots_path = g_getenv("SKIM_REPLAY_SPOTS");
  char *dlog = g_strdup_printf("%s.decodes.log",
                               strcmp(path, "-") ? path
                               : spots_path && spots_path[0] ? spots_path
                                                             : "stdin");
  remove(dlog);                        /* fresh log — runs must diff cleanly  */
  /* SKIM_MODE=rtty replays through the RTTY backend + wide bank (the same
   * config path the app's Mode preference takes); default CW. */
  const char *menv = g_getenv("SKIM_MODE");
  const gboolean rtty = menv && g_ascii_strcasecmp(menv, "rtty") == 0;
  SkimPipelineConfig cfg = {
    .cw_engine = SKIM_CW_ENGINE_V3,    /* the branch default; SKIM_CW_ENGINE overrides */
    .host = NULL,
    .port = 0,
    .iq_rate = 0,
    .mode = rtty ? SKIM_PIPELINE_MODE_RTTY : SKIM_PIPELINE_MODE_CW,
    .chan_bw_hz = 0,                   /* mode default: 125 Hz CW, 250 RTTY  */
    .dict_path = g_file_test(dict, G_FILE_TEST_EXISTS) ? dict : NULL,
    .decode_log_path = dlog,
    /* SKIM_REPLAY_TAP / SKIM_REPLAY_ROWS: the feed-gate learning logs
     * (gatelog.h) of this replay — a decode tap for ionospotter-tap-replay and
     * the gate's rows, as ionospotter writes them with [feed] learn. */
    .tap_path = g_getenv("SKIM_REPLAY_TAP"),
    .gatelog_path = g_getenv("SKIM_REPLAY_ROWS"),
  };
  const char *fenv = g_getenv("SKIM_REPLAY_FEED");
  const char *senv = g_getenv("SKIM_REPLAY_SPOTS");
  if (senv && senv[0]) {
    g_spots = fopen(senv, "w");
    if (!g_spots) {
      fprintf(stderr, "cannot write %s\n", senv);
      return 2;
    }
    if (!fenv || !fenv[0]) { fenv = "new"; }
    cfg.rbn_any_caller = TRUE;
  }
  SkimRbnFeed *feed = NULL;
  if (fenv && fenv[0]) {
    GError *ferr = NULL;
    feed = skim_rbn_feed_new("REPLAY", 0, &ferr);
    if (!feed) {
      fprintf(stderr, "feed: %s\n", ferr ? ferr->message : "?");
      g_clear_error(&ferr);
      return 1;
    }
    cfg.rbn = feed;
    if (g_ascii_strcasecmp(fenv, "old") == 0) {
      cfg.rbn_min_hearings = 1;
      cfg.rbn_settle_s = -1;
    }
    g_setenv("SKIM_FEED_TRACE", "1", FALSE);
  }
  /* SKIM_CW_ENGINE=v1|v2|v3|deepcw picks the CW engine (the app's "CW engine"
   * preference takes the same config field); the pipeline resolves the
   * DeepCW availability itself and falls back to v2 with a warning. A
   * replay runs DeepCW inference INLINE (deterministic, stream order) —
   * the app uses the async workers. */
  g_setenv("SKIM_DEEPCW_SYNC", "1", FALSE);
  g_setenv("SKIM_DCW4_SYNC", "1", FALSE);    /* CW v4 the same way */
  g_setenv("SKIM_DRTTY_SYNC", "1", FALSE);   /* and the DeepRTTY engine */
  SkimPipeline *rp = NULL;                 /* SKIM_REPLAY_RTTY_PAIRS: RTTY beside */
  const char *penv = g_getenv("SKIM_REPLAY_RTTY_PAIRS");
  if (!rtty && penv && penv[0] && strcmp(penv, "0") != 0) {
    cfg.rtty_pairs = skim_rtty_pairs_new();
    const SkimPipelineConfig rc = { .mode = SKIM_PIPELINE_MODE_RTTY,
                                    .rtty_pairs = cfg.rtty_pairs };
    rp = skim_pipeline_new(&rc);
    GError *rerr = NULL;
    if (!skim_pipeline_start_offline(rp, &rerr)) {
      fprintf(stderr, "FAIL — RTTY beside: %s\n", rerr ? rerr->message : "?");
      return 1;
    }
  }
  /* SKIM_REPLAY_B: antenna B beside the file (docs/PHASING.md) */
  static Src src_b;
  const char *bpath = g_getenv("SKIM_REPLAY_B");
  char *bpair = NULL;               /* a [record] pair: A's .meta names B */
  if (!(bpath && bpath[0]) && !src.wav) {
    char *mt = g_strdup_printf("%s.meta", path), *body = NULL;
    if (g_file_get_contents(mt, &body, NULL, NULL)) {
      const char *hit = strstr(body, "\npair_b: ");
      if (hit) {
        hit += 9;
        const char *e = strchr(hit, '\n');
        char *name = g_strndup(hit, e ? (gsize)(e - hit) : strlen(hit));
        char *dir = g_path_get_dirname(path);
        bpair = g_build_filename(dir, g_strstrip(name), NULL);
        g_free(dir);
        g_free(name);
        bpath = bpair;
      }
    }
    g_free(body);
    g_free(mt);
  }
  const gboolean phased = bpath && bpath[0];
  SkimCombinerConfig pcfg;
  skim_combiner_config_default(&pcfg);
  if (phased) {
    if (!src_open(&src_b, bpath)) {
      fprintf(stderr, "cannot open %s\n", bpath);
      return 2;
    }
    const char *pm = g_getenv("SKIM_REPLAY_PHASE");
    if (pm && pm[0] && !skim_phase_mode_parse(pm, &pcfg.mode)) {
      fprintf(stderr, "SKIM_REPLAY_PHASE=%s: auto, mvdr, mrc, fixed, a or b\n", pm);
      return 2;
    }
    cfg.phased = TRUE;
    cfg.phase = &pcfg;
  }
  SkimPipeline *p = skim_pipeline_new(&cfg);
  if (phased) {
    printf("phased: antenna B %s, mode %s\n", bpath, skim_phase_mode_name(pcfg.mode));
  }
  printf("=== ionospotter-replay %s — %.0f Hz, centre %.0f Hz, %s%s, engine %s, "
         "dict %s ===\n",
         path, rate, center, rtty ? "RTTY" : "CW",
         rp ? " (off the RTTY pairs an RTTY pipeline copies)" : "",
         skim_pipeline_cw_engine_name(p), cfg.dict_path ? "yes" : "NO");
  g_free(dict);
  g_stations = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  skim_pipeline_set_text_cb(p, text_cb, NULL);
  skim_pipeline_set_station_cb(p, station_cb, NULL);
  skim_pipeline_set_station_gone_cb(p, gone_cb, NULL);
  if (g_spots) { skim_pipeline_set_feed_cb(p, feed_cb, NULL); }

  GError *err = NULL;
  if (!skim_pipeline_start_offline(p, &err)) {
    fprintf(stderr, "FAIL — %s\n", err ? err->message : "?");
    g_clear_error(&err);
    return 1;
  }

  GArray *holds = holds_parse(g_getenv("SKIM_REPLAY_HOLDS"));
  GArray *mutes = holds_parse(g_getenv("SKIM_REPLAY_MUTE"));
  if (holds->len) { printf("TX holds replayed: %u\n", holds->len / 2); }
  if (mutes->len) { printf("muted intervals: %u\n", mutes->len / 2); }

  gint64 t0 = g_get_monotonic_time();
  static float buf[BLK * 2];
  guint64 frames = 0;
  size_t n;
  {
    const char *from = g_getenv("SKIM_REPLAY_FROM");
    if (from && from[0]) {
      frames = (guint64)(g_ascii_strtod(from, NULL) * rate) / BLK * BLK;
      src_skip(&src, frames);
      if (phased) { src_skip(&src_b, frames); }
      frames = src.frames;
    }
  }
  g_utc0 = src.start_unix;
  if (src.start_unix) {                /* tap/rows wall clock = real UTC     */
    skim_pipeline_set_wall_origin(
        p, (gint64)((src.start_unix + (double)frames / rate) * G_USEC_PER_SEC));
  }
  if (src.start_unix) {
    GDateTime *dt = g_date_time_new_from_unix_utc((gint64)src.start_unix);
    char *ts = g_date_time_format(dt, "%Y-%m-%d %H:%M:%S");
    printf("recording starts %s.%03d UTC\n", ts,
           (int)(fmod(src.start_unix, 1.0) * 1000 + 0.5));
    g_free(ts);
    g_date_time_unref(dt);
  }
  const char *to_env = g_getenv("SKIM_REPLAY_TO");
  const guint64 frames_to = to_env && to_env[0]
      ? (guint64)(g_ascii_strtod(to_env, NULL) * rate) : G_MAXUINT64;
  const guint64 frames_from = frames;
  const char *nz_env = g_getenv("SKIM_REPLAY_NOISE_DB");
  const double nz_db = nz_env && nz_env[0] ? g_ascii_strtod(nz_env, NULL) : 0.0;
  const char *nz_seed = g_getenv("SKIM_REPLAY_NOISE_SEED");
  if (nz_seed && nz_seed[0]) { nz_s ^= g_ascii_strtoull(nz_seed, NULL, 10) * 0xD1B54A32D192ED03ull; }
  double nz_sig = -1.0;                /* per component; < 0 = not measured */
  GArray *nz_pw = nz_db > 0 ? g_array_new(FALSE, FALSE, sizeof(float)) : NULL;
  static float buf_b[BLK * 2];
  /* a pair: what phasing measured over the whole run (a second a sample),
   * and SKIM_REPLAY_BAND_OUT's band-level combination */
  guint64 ph_upd = 0;
  double ph_sum[6] = { 0 };            /* meas, over A, over B, B − A, lost, ref B */
  guint ph_n[6] = { 0 }, ph_guard = 0, ph_stn = 0, ph_l2 = 0, ph_ticks = 0;
  const char *bout_path = phased ? g_getenv("SKIM_REPLAY_BAND_OUT") : NULL;
  FILE *bout = bout_path && bout_path[0] ? fopen(bout_path, "wb") : NULL;
  SkimBandCombine *bcomb = bout ? skim_band_combine_new(rate, 0) : NULL;
  float *bc_ca = bout ? g_new(float, 2 * 16384) : NULL, *bc_cb = bout ? g_new(float, 2 * 16384) : NULL;
  static float buf_y[BLK * 2];
  guint64 bout_next = 0, bout_frames = 0;
  while (frames < frames_to && (n = src_read(&src, buf, BLK)) > 0) {
    size_t nb = 0;
    if (phased) {
      nb = src_read(&src_b, buf_b, n);
      if (nb < n) { memset(buf_b + 2 * nb, 0, (n - nb) * 2 * sizeof(float)); }
    }
    if (nz_pw && nz_sig < 0) {
      for (size_t i = 0; i < n; i++) {
        const float pw = buf[2 * i] * buf[2 * i] + buf[2 * i + 1] * buf[2 * i + 1];
        g_array_append_val(nz_pw, pw);
      }
      if (nz_pw->len >= (guint)(2.0 * rate)) {
        qsort(nz_pw->data, nz_pw->len, sizeof(float), nz_fcmp);
        const double floor_pw = g_array_index(nz_pw, float, nz_pw->len / 2) / M_LN2;
        nz_sig = sqrt(0.5 * floor_pw * (pow(10.0, nz_db / 10.0) - 1.0));
        printf("noise shift: +%.1f dB over a floor of %.3g per sample (sigma %.3g)\n",
               nz_db, floor_pw, nz_sig);
      }
    }
    if (nz_sig > 0) {
      for (size_t i = 0; i < n; i++) {
        const double r = sqrt(-2.0 * log(nz_u())), ph = 2.0 * G_PI * nz_u();
        buf[2 * i]     += (float)(nz_sig * r * cos(ph));
        buf[2 * i + 1] += (float)(nz_sig * r * sin(ph));
      }
      for (size_t i = 0; phased && i < n; i++) {
        const double r = sqrt(-2.0 * log(nz_u())), ph = 2.0 * G_PI * nz_u();
        buf_b[2 * i]     += (float)(nz_sig * r * cos(ph));
        buf_b[2 * i + 1] += (float)(nz_sig * r * sin(ph));
      }
    }
    if (holds->len) {
      skim_pipeline_set_tx_hold(p, holds_tx_at(holds, (double)frames / rate));
    }
    for (guint m = 0; m + 1 < mutes->len; m += 2) {
      const double a = g_array_index(mutes, double, m) * rate - (double)frames;
      const double z = g_array_index(mutes, double, m + 1) * rate - (double)frames;
      if (z <= 0 || a >= (double)n) { continue; }
      const gsize i0 = a > 0 ? (gsize)a : 0, i1 = z < (double)n ? (gsize)z : n;
      memset(buf + 2 * i0, 0, (i1 - i0) * 2 * sizeof(float));
      if (phased) { memset(buf_b + 2 * i0, 0, (i1 - i0) * 2 * sizeof(float)); }
    }
    if (rp) { skim_pipeline_feed(rp, buf, (guint)n, rate, center); }
    if (phased) {
      skim_pipeline_feed2(p, buf, nb ? buf_b : NULL, (guint)n, rate, center);
      SkimPipelinePhase s1;
      if (skim_pipeline_phase_snapshot(p, &s1, NULL, NULL, NULL, 0) && s1.updates != ph_upd) {
        ph_upd = s1.updates;
        const SkimPhaseSummary *u = &s1.sum;
        const double v[6] = { u->meas_db, u->meas_a_db, u->meas_b_db, u->meas_ab_db,
                              u->meas_lost, u->ref_b };
        for (int k = 0; k < 6; k++) {
          if (!isnan(v[k])) { ph_sum[k] += v[k]; ph_n[k]++; }
        }
        ph_guard += u->guarded;
        ph_stn += u->meas_n;
        ph_l2 += u->layer2;
        ph_ticks++;
      }
      if (bout) {
        if (frames >= bout_next) {             /* once a stream second, as live */
          bout_next = frames + (guint64)rate;
          double first = 0, spacing = 0;
          const guint nc = g_getenv("SKIM_REPLAY_BAND_OUT_WF")
                               ? skim_pipeline_phase_band_coef(p, bc_ca, bc_cb, 16384, &first, &spacing)
                               : skim_pipeline_phase_digi_coef(p, bc_ca, bc_cb, 16384, &first, &spacing);
          if (nc) { skim_band_combine_set_weights(bcomb, bc_ca, bc_cb, nc, first, spacing); }
        }
        skim_band_combine_process(bcomb, buf, nb ? buf_b : buf, buf_y, (guint)n);
        fwrite(buf_y, 2 * sizeof(float), n, bout);
        bout_frames += n;
      }
    } else {
      skim_pipeline_feed(p, buf, (guint)n, rate, center);
    }
    frames += n;
  }
  if (bout) {
    fclose(bout);
    char *mp = g_strdup_printf("%s.meta", bout_path);
    char *mt = g_strdup_printf("file: %s\nsource: ionospotter-replay SKIM_REPLAY_BAND_OUT (%s, mode %s)\n"
                               "format: cf32 interleaved I,Q — TRUE spectrum orientation\n"
                               "center_hz: %.0f\nrate_hz: %.0f\nstart_unix: %.3f\nframes: %" G_GUINT64_FORMAT "\n",
                               bout_path, path, skim_phase_mode_name(pcfg.mode), center, rate,
                               src.start_unix, bout_frames);
    g_file_set_contents(mp, mt, -1, NULL);
    g_free(mp);
    g_free(mt);
    skim_band_combine_free(bcomb);
    g_free(bc_ca);
    g_free(bc_cb);
  }
  if (src.f != stdin) { fclose(src.f); }
  if (feed) {                          /* let the held calls settle          */
    memset(buf, 0, sizeof(buf));
    for (guint64 q = 0; q < (guint64)(10 * rate); q += BLK) {
      if (rp) { skim_pipeline_feed(rp, buf, BLK, rate, center); }
      skim_pipeline_feed2(p, buf, phased ? buf : NULL, BLK, rate, center);
    }
  }
  if (phased && src_b.f != stdin) { fclose(src_b.f); }
  SkimPipelinePhase phs;
  const gboolean have_phase = phased && skim_pipeline_phase_snapshot(p, &phs, NULL, NULL,
                                                                     NULL, 0);
  g_array_free(holds, TRUE);
  g_array_free(mutes, TRUE);
  if (nz_pw) { g_array_free(nz_pw, TRUE); }
  double wall   = (double)(g_get_monotonic_time() - t0) / G_USEC_PER_SEC;
  double stream = (double)(frames - frames_from) / rate;

  skim_pipeline_stop(p);

  /* Station table, sorted by frequency — the band as the decoder saw it. */
  GPtrArray *rows = g_ptr_array_new();
  GHashTableIter it;
  gpointer key, val;
  g_hash_table_iter_init(&it, g_stations);
  while (g_hash_table_iter_next(&it, &key, &val)) { g_ptr_array_add(rows, val); }
  g_ptr_array_sort(rows, by_freq);
  printf("\n%-12s %10s %5s %5s %7s %6s %3s%s\n",
         "call", "kHz", rtty ? "bd" : "wpm", "dB", "reports", "score", "cq",
         phased ? "   SNR_A  SNR_B  SNR_Y   gain" : "");
  for (guint i = 0; i < rows->len; i++) {
    const SkimStation *st = g_ptr_array_index(rows, i);
    char khz[G_ASCII_DTOSTR_BUF_SIZE];
    g_ascii_formatd(khz, sizeof(khz), "%.2f", st->freq_hz / 1000.0);
    printf("%-12s %10s %5.0f %5.0f %7u %6.2f %3s", st->call, khz, st->speed,
           st->snr_db, st->reports, st->score, st->cq ? "CQ" : "");
    if (phased && st->phased) {
      printf("  %+6.1f %+6.1f %+6.1f %+6.1f", st->snr2_a_db, st->snr2_b_db, st->snr2_db,
             st->phase_gain_db);
    }
    printf("\n");
  }

  printf("\nsummary: %.1f s stream in %.1f s wall (%.1fx), %" G_GUINT64_FORMAT
         " frames, %" G_GUINT64_FORMAT " fragments, %u stations\n",
         stream, wall, stream / MAX(wall, 0.001), frames, g_fragments,
         rows->len);
  printf("decode log: %s\n", dlog);
  if (have_phase) {
    const SkimPhaseSummary *u = &phs.sum;
    printf("phasing (%s%s, the last update): stations %u, gain over the better antenna "
           "%+.1f dB (over A %+.1f), floor drop %+.1f dB (p90 %+.1f, D_max %.1f, |γ|² %.3f), "
           "groups ≥ 3 dB %.0f %%, B carried %.0f %%, same direction %.0f %%; estimates: "
           "gain %+.1f, drop %+.1f\n",
           skim_phase_mode_name(phs.mode), phs.b_missing ? ", B missing" : "", u->stations,
           u->gain_db, u->gain_a_db, u->drop_db, u->drop_p90_db, u->dmax_db, u->coherence,
           100 * u->drop_share, 100 * u->share_b, 100 * u->same_dir, u->gain_est_db,
           u->drop_est_db);
    /* over the whole run, measured on the decoders' marks and spaces */
#define PH_MEAN(k) (ph_n[k] ? ph_sum[k] / ph_n[k] : NAN)
    printf("phasing measured (%s, the run's mean of each second's median): over the better "
           "antenna %+.2f dB, over A %+.2f, over B %+.2f, B over A %+.2f; %.1f stations a second, "
           "under the better antenna by 0.5 dB or more %.0f %%; reference B in %.0f %% of the "
           "groups (B/A power %+.1f dB); guarded %.2f channels a second, layer 2 %.1f\n",
           skim_phase_mode_name(phs.mode), PH_MEAN(0), PH_MEAN(1), PH_MEAN(2), PH_MEAN(3),
           ph_ticks ? (double)ph_stn / ph_ticks : 0.0, 100 * PH_MEAN(4), 100 * PH_MEAN(5),
           u->ref_ba_db, ph_ticks ? (double)ph_guard / ph_ticks : 0.0,
           ph_ticks ? (double)ph_l2 / ph_ticks : 0.0);
#undef PH_MEAN
  }
  if (rp) {
    printf("on RTTY pairs: %" G_GUINT64_FORMAT " CW decodes dropped\n",
           skim_pipeline_rtty_suppressed(p));
  }
  if (feed) {
    double ms, ss, fs;
    guint mh;
    skim_pipeline_rbn_policy(p, &ms, &mh, &ss, &fs);
    printf("feed policy: score >= %.2f, %u hearings, %.0f s settle, %.0f s "
           "fresh — %" G_GUINT64_FORMAT " lines\n", ms, mh, ss, fs,
           skim_pipeline_rbn_spots(p));
  }

  g_ptr_array_free(rows, TRUE);
  g_hash_table_destroy(g_stations);
  skim_pipeline_free(p);
  if (rp) {
    skim_pipeline_stop(rp);
    skim_pipeline_free(rp);
    skim_rtty_pairs_unref(cfg.rtty_pairs);
  }
  if (feed) { skim_rbn_feed_free(feed); }
  if (g_spots) { fclose(g_spots); }
  g_free(dlog);
  return 0;
}
