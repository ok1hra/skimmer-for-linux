/*
 * ionospotter-rbn-test — offline gate for M6: the RBN telnet feed.
 *
 * Units (a local telnet sink against the feed alone):
 *   - login handshake (banner, prompt, hello), the answer to SKIMMER/SETT,
 *   - spot line format: the classic cluster line the RBN Aggregator parses
 *     (DX de <call>-#: kHz call CW dB WPM CQ HHMMZ, CRLF-terminated),
 *   - broadcast to several logged-in clients, client/line counters,
 *   - a disconnected client leaves the count,
 *   - a relay feed with a delay (the RBN's port beside the local feed):
 *     the local line at once, the relayed one delay seconds later with the
 *     time it was spotted, held in the meantime,
 *   - spots from other skimmers (a peer, a hub's worker): one the feed already
 *     sent within 300 Hz / 600 s is dropped, whoever sent it; a sink hands
 *     its spots to its tap and listens nowhere.
 *
 * Integration: the OFFLINE pipeline (skim_pipeline_feed) chews a synthesized
 * 48 kHz band with three stations — OK1BR calling CQ TEST, DL1ABC calling
 * CQ, and IK2ABC answering S&P (no CQ context) — with the RBN feed wired in.
 * The telnet sink must capture exactly the two CALLING stations at the right
 * kHz, ONCE each (dedup across two passes of the band), and never IK2ABC:
 * S&P answers do not own the frequency, so they stay off the network even
 * though the station tracker lists them. The same band tuned 30 kHz lower
 * puts DL1ABC on 6982.5 kHz, below the 40 m band: it must stay off too.
 *
 * Feed policy (hearings + settle): a second band, one pass, with what
 * skimmer-compare caught going out unconfirmed (2026-10-01) — SM7XYZ keyed
 * ONCE after "CQ DE" (a lone copy scores 0.90, at the 0.90 threshold),
 * and IZ3NYG whose fist tears every copy into "IZ3N YG" (IZ3N validates one
 * token before the join does). Under the default policy neither SM7XYZ nor
 * IZ3N may reach the wire, IZ3NYG must; with hearings=1 and no settle (the
 * old policy) both garbles DO go out — proof the band exercises the gate.
 * Then the ghost: the band falls quiet past the station table's TTL, and
 * "VVV VVV" is keyed on OK1BR's frequency. The extractor ages by tokens, so
 * OK1BR is still its best candidate and gets reported again — with the
 * freshness gate (fresh_s 120) it must not go out a second time (it was
 * last READ 140 s ago); the old policy and hearings + settle alone (today's
 * default: the freshness gate is opt-in) do send it — with the RBN memo off
 * (SKIM_RBN_MEMO=0): the memo kept past the station table stops a
 * same-frequency comeback inside the re-spot interval by itself.
 *
 * Learning logs (gatelog.h): the same band with the decode tap and the gate
 * rows on. The rows must hold what a learned gate needs (a station record
 * with the hand gate's verdict, candidates below the spot threshold, the
 * feed's events), and the tap replayed through skim_pipeline_tap_* must
 * write the tap back byte for byte and the same rows again.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include <gio/gio.h>
#include <locale.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "engine/pipeline.h"
#include "engine/rbn_feed.h"

#define RATE   48000
#define CENTER 7020000.0
#define BLK    2048

static int fails, checks;
static void check(const char *what, int ok) {
  checks++;
  if (!ok) { fails++; }
  printf("  %-4s %s\n", ok ? "ok" : "FAIL", what);
}

/* --- telnet sink: connect, capture everything on a reader thread ---------------- */

typedef struct {
  GSocketConnection *conn;
  GThread           *reader;
  GMutex             lock;
  GString           *rx;
} Cap;

static gpointer cap_reader(gpointer data) {
  Cap *c = data;
  GInputStream *in = g_io_stream_get_input_stream(G_IO_STREAM(c->conn));
  char buf[512];
  for (;;) {
    gssize n = g_input_stream_read(in, buf, sizeof(buf), NULL, NULL);
    if (n <= 0)
      break;
    g_mutex_lock(&c->lock);
    g_string_append_len(c->rx, buf, n);
    g_mutex_unlock(&c->lock);
  }
  return NULL;
}

static Cap *cap_new(guint16 port) {
  GSocketClient *sc = g_socket_client_new();
  GSocketConnection *conn =
      g_socket_client_connect_to_host(sc, "127.0.0.1", port, NULL, NULL);
  g_object_unref(sc);
  if (!conn)
    return NULL;
  Cap *c = g_new0(Cap, 1);
  c->conn = conn;
  c->rx   = g_string_new(NULL);
  g_mutex_init(&c->lock);
  c->reader = g_thread_new("cap-reader", cap_reader, c);
  return c;
}

static gboolean cap_wait(Cap *c, const char *needle, int ms) {
  for (int t = 0; t < ms; t += 20) {
    g_mutex_lock(&c->lock);
    gboolean hit = strstr(c->rx->str, needle) != NULL;
    g_mutex_unlock(&c->lock);
    if (hit)
      return TRUE;
    g_usleep(20 * 1000);
  }
  return FALSE;
}

static gboolean cap_send(Cap *c, const char *s) {
  GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(c->conn));
  return g_output_stream_write_all(out, s, strlen(s), NULL, NULL, NULL);
}

/* The CALL FIELD of a DX line, never the spotter: "DX de OK1BR-#: …" would
 * otherwise make every line match OK1BR. The call field is space-padded, so
 * match " CALL ". */
static gboolean line_spots(const char *line, const char *call) {
  if (!g_str_has_prefix(line, "DX de"))
    return FALSE;
  char *needle = g_strdup_printf(" %s ", call);
  gboolean hit = strstr(line, needle) != NULL;
  g_free(needle);
  return hit;
}

/* First captured DX line spotting call (dup'd), or NULL. */
static char *cap_line(Cap *c, const char *call) {
  char *found = NULL;
  g_mutex_lock(&c->lock);
  char **lines = g_strsplit(c->rx->str, "\r\n", -1);
  for (char **l = lines; *l && !found; l++) {
    if (line_spots(*l, call)) { found = g_strdup(*l); }
  }
  g_strfreev(lines);
  g_mutex_unlock(&c->lock);
  return found;
}

static int cap_count(Cap *c, const char *call) {
  int n = 0;
  g_mutex_lock(&c->lock);
  char **lines = g_strsplit(c->rx->str, "\r\n", -1);
  for (char **l = lines; *l; l++) {
    if (line_spots(*l, call)) { n++; }
  }
  g_strfreev(lines);
  g_mutex_unlock(&c->lock);
  return n;
}

static void cap_free(Cap *c) {
  if (!c)
    return;
  /* shutdown(2) wakes the blocking read with EOF — close(2) would not. */
  g_socket_shutdown(g_socket_connection_get_socket(c->conn), TRUE, TRUE, NULL);
  g_thread_join(c->reader);
  g_io_stream_close(G_IO_STREAM(c->conn), NULL, NULL);
  g_object_unref(c->conn);
  g_string_free(c->rx, TRUE);
  g_mutex_clear(&c->lock);
  g_free(c);
}

/* --- CW band synthesis (as the M5 gate, plus an S&P station) --------------------- */

static const struct { char ch; const char *m; } MORSE[] = {
  {'A',".-"},{'B',"-..."},{'C',"-.-."},{'D',"-.."},{'E',"."},{'F',"..-."},
  {'G',"--."},{'H',"...."},{'I',".."},{'J',".---"},{'K',"-.-"},{'L',".-.."},
  {'M',"--"},{'N',"-."},{'O',"---"},{'P',".--."},{'Q',"--.-"},{'R',".-."},
  {'S',"..."},{'T',"-"},{'U',"..-"},{'V',"...-"},{'W',".--"},{'X',"-..-"},
  {'Y',"-.--"},{'Z',"--.."},{'0',"-----"},{'1',".----"},{'2',"..---"},
  {'3',"...--"},{'4',"....-"},{'5',"....."},{'6',"-...."},{'7',"--..."},
  {'8',"---.."},{'9',"----."},
};
static const char *morse_of(char ch) {
  for (guint i = 0; i < G_N_ELEMENTS(MORSE); i++) {
    if (MORSE[i].ch == ch) { return MORSE[i].m; }
  }
  return NULL;
}
static void key_run(GArray *env, double samps, float on) {
  guint n = (guint)(samps + 0.5);
  for (guint i = 0; i < n; i++) { g_array_append_val(env, on); }
}
static GArray *gen_env(const char *text, double wpm) {
  GArray *env = g_array_new(FALSE, FALSE, sizeof(float));
  double dit = 1.2 / wpm * RATE;
  key_run(env, 3 * dit, 0);
  for (const char *p = text; *p; p++) {
    if (*p == ' ') { key_run(env, 7 * dit, 0); continue; }
    const char *m = morse_of(*p);
    if (!m) { continue; }
    for (const char *e = m; *e; e++) {
      key_run(env, *e == '-' ? 3 * dit : dit, 1);
      if (e[1]) { key_run(env, dit, 0); }
    }
    key_run(env, 3 * dit, 0);
  }
  key_run(env, 0.8 * RATE, 0);
  return env;
}
static void shape_env(GArray *env, double rate) {
  guint L = (guint)(rate * 0.005);
  float *w = g_new(float, L);
  double sum = 0.0;
  for (guint i = 0; i < L; i++) {
    w[i] = 0.5f - 0.5f * (float)cos(2.0 * G_PI * i / (L - 1));
    sum += w[i];
  }
  for (guint i = 0; i < L; i++) { w[i] = (float)(w[i] / sum); }
  float *src = (float *)env->data;
  float *dst = g_new0(float, env->len);
  for (guint n = 0; n < env->len; n++) {
    float acc = 0.0f;
    guint kmax = MIN(L, n + 1);
    for (guint k = 0; k < kmax; k++) { acc += w[k] * src[n - k]; }
    dst[n] = acc;
  }
  memcpy(src, dst, env->len * sizeof(float));
  g_free(dst);
  g_free(w);
}
static double gauss(GRand *r) {
  double u1 = 1.0 - g_rand_double(r), u2 = g_rand_double(r);
  return sqrt(-2.0 * log(u1)) * cos(2.0 * G_PI * u2);
}

static float *g_band;
static guint  g_band_frames;

static void build_band(void) {
  GRand *rng = g_rand_new_with_seed(20260715);
  GArray *ea = gen_env("VVV CQ TEST DE OK1BR OK1BR K", 20);
  GArray *eb = gen_env("VVV CQ DE DL1ABC DL1ABC K", 24);
  GArray *ec = gen_env("OK1BR DE IK2ABC IK2ABC K", 28);   /* S&P — no CQ    */
  shape_env(ea, RATE);
  shape_env(eb, RATE);
  shape_env(ec, RATE);
  g_band_frames = MAX(MAX(ea->len, eb->len), ec->len) + RATE / 2;
  g_band = g_new0(float, (gsize)g_band_frames * 2);
  double pa = 0, pb = 0, pc = 0;
  const double da = 2.0 * G_PI * 12018.0 / RATE;
  const double db = 2.0 * G_PI * -7480.0 / RATE;
  const double dc = 2.0 * G_PI * -15000.0 / RATE;
  for (guint i = 0; i < g_band_frames; i++) {
    double a = i < ea->len ? 0.50 * g_array_index(ea, float, i) : 0.0;
    double b = i < eb->len ? 0.30 * g_array_index(eb, float, i) : 0.0;
    double c = i < ec->len ? 0.35 * g_array_index(ec, float, i) : 0.0;
    g_band[2 * i]     = (float)(a * cos(pa) + b * cos(pb) + c * cos(pc) +
                                0.005 * gauss(rng));
    g_band[2 * i + 1] = (float)(a * sin(pa) + b * sin(pb) + c * sin(pc) +
                                0.005 * gauss(rng));
    pa += da;
    pb += db;
    pc += dc;
  }
  g_array_free(ea, TRUE);
  g_array_free(eb, TRUE);
  g_array_free(ec, TRUE);
  g_rand_free(rng);
}

/* The feed-policy band: one pass, no repeats of the band itself. */
static float *g_pol;
static guint  g_pol_frames;

static void build_policy_band(void) {
  GRand *rng = g_rand_new_with_seed(20261001);
  GArray *ea = gen_env("VVV CQ DE SM7XYZ K", 22);             /* one copy   */
  GArray *eb = gen_env("VVV CQ CQ DE IZ3N YG IZ3N YG K", 22); /* torn call  */
  GArray *ec = gen_env("VVV CQ DE OK1BR OK1BR K", 22);        /* control    */
  shape_env(ea, RATE);
  shape_env(eb, RATE);
  shape_env(ec, RATE);
  g_pol_frames = MAX(MAX(ea->len, eb->len), ec->len) + RATE / 2;
  g_pol = g_new0(float, (gsize)g_pol_frames * 2);
  double pa = 0, pb = 0, pc = 0;
  const double da = 2.0 * G_PI * 12018.0 / RATE;
  const double db = 2.0 * G_PI * -7480.0 / RATE;
  const double dc = 2.0 * G_PI * -15000.0 / RATE;
  for (guint i = 0; i < g_pol_frames; i++) {
    double a = i < ea->len ? 0.40 * g_array_index(ea, float, i) : 0.0;
    double b = i < eb->len ? 0.40 * g_array_index(eb, float, i) : 0.0;
    double c = i < ec->len ? 0.40 * g_array_index(ec, float, i) : 0.0;
    g_pol[2 * i]     = (float)(a * cos(pa) + b * cos(pb) + c * cos(pc) +
                               0.005 * gauss(rng));
    g_pol[2 * i + 1] = (float)(a * sin(pa) + b * sin(pb) + c * sin(pc) +
                               0.005 * gauss(rng));
    pa += da;
    pb += db;
    pc += dc;
  }
  g_array_free(ea, TRUE);
  g_array_free(eb, TRUE);
  g_array_free(ec, TRUE);
  g_rand_free(rng);
}

typedef struct { int sm7xyz, iz3n, iz3nyg, ok1br, ok1br_ghost, lines; } PolicyOut;

static void feed_quiet(SkimPipeline *p, GRand *rng, double secs) {
  static float quiet[BLK * 2];
  for (guint off = 0; off < secs * RATE; off += BLK) {
    for (guint i = 0; i < BLK * 2; i++) { quiet[i] = (float)(0.005 * gauss(rng)); }
    skim_pipeline_feed(p, quiet, BLK, RATE, CENTER);
  }
}

/* Keying without a call on OK1BR's frequency (-15 kHz) — the noise that
 * brings a stale candidate back. */
static void feed_ghost(SkimPipeline *p, GRand *rng) {
  GArray *e = gen_env("VVV VVV", 22);
  shape_env(e, RATE);
  float *buf = g_new(float, BLK * 2);
  double ph = 0;
  const double dph = 2.0 * G_PI * -15000.0 / RATE;
  for (guint off = 0; off + BLK <= e->len; off += BLK) {
    for (guint i = 0; i < BLK; i++) {
      const double a = 0.40 * g_array_index(e, float, off + i);
      buf[2 * i]     = (float)(a * cos(ph) + 0.005 * gauss(rng));
      buf[2 * i + 1] = (float)(a * sin(ph) + 0.005 * gauss(rng));
      ph += dph;
    }
    skim_pipeline_feed(p, buf, BLK, RATE, CENTER);
  }
  g_free(buf);
  g_array_free(e, TRUE);
}

static void wait_lines(Cap *a, const char *call, int n) {
  for (int t = 0; t < 5000 && cap_count(a, call) < n; t += 50) {
    g_usleep(50 * 1000);                               /* broadcast is async */
  }
  g_usleep(300 * 1000);
}

/* One pass of the policy band through a fresh pipeline + feed, then quiet
 * band noise long enough for every held call to settle. */
static PolicyOut policy_run(guint hearings, double settle_s, double fresh_s,
                            double fold_s) {
  PolicyOut o = { 0 };
  GError *err = NULL;
  SkimRbnFeed *f = skim_rbn_feed_new("OK1BR", 0, &err);
  Cap *a = cap_new(skim_rbn_feed_port(f));
  cap_wait(a, "Please enter your call:", 3000);
  cap_send(a, "AGGR\r\n");
  cap_wait(a, "Hello AGGR", 3000);
  SkimPipelineConfig cfg = {
    .chan_bw_hz       = 125.0,
    .rbn              = f,
    .rbn_min_hearings = hearings,
    .rbn_settle_s     = settle_s,
    .rbn_fresh_s      = fresh_s,
    .rbn_fold_s       = fold_s,
  };
  SkimPipeline *p = skim_pipeline_new(&cfg);
  skim_pipeline_start_offline(p, &err);
  for (guint off = 0; off + BLK <= g_pol_frames; off += BLK) {
    skim_pipeline_feed(p, g_pol + 2 * (gsize)off, BLK, RATE, CENTER);
  }
  GRand *rng = g_rand_new_with_seed(7);
  feed_quiet(p, rng, 65);               /* > settle, > the no-dictionary hold */
  wait_lines(a, "OK1BR", 1);
  o.sm7xyz = cap_count(a, "SM7XYZ");
  o.iz3n   = cap_count(a, "IZ3N");
  o.iz3nyg = cap_count(a, "IZ3NYG");
  o.ok1br  = cap_count(a, "OK1BR");
  /* the ghost: past the station TTL (120 s), then keying without a call */
  feed_quiet(p, rng, 130);
  feed_ghost(p, rng);
  feed_quiet(p, rng, 65);                 /* > the no-dictionary hold too */
  g_rand_free(rng);
  wait_lines(a, "OK1BR", o.ok1br + 1);
  o.ok1br_ghost = cap_count(a, "OK1BR") - o.ok1br;
  g_mutex_lock(&a->lock);
  for (const char *q = a->rx->str; (q = strstr(q, "DX de")) != NULL; q++) {
    o.lines++;
  }
  g_mutex_unlock(&a->lock);
  printf("       hearings %u, settle %+.0f s, fresh %+.0f s: SM7XYZ %d, IZ3N %d, "
         "IZ3NYG %d, OK1BR %d, ghost OK1BR %d (%d lines)\n", hearings, settle_s,
         fresh_s, o.sm7xyz, o.iz3n, o.iz3nyg, o.ok1br, o.ok1br_ghost, o.lines);
  skim_pipeline_stop(p);
  skim_pipeline_free(p);
  cap_free(a);
  skim_rbn_feed_free(f);
  return o;
}

/* --- learning logs (gatelog.h): tap round trip ------------------------------------ */

/* The time fields of a gate row: {"ev":"…","w":W,"t":T,…}. The rest of the
 * line (the row with both numbers cut out) lands in rest. */
static gboolean row_split(const char *line, double *w, double *t, GString *rest) {
  const char *pw = strstr(line, "\"w\":"), *pt = strstr(line, ",\"t\":");
  if (!pw || !pt || pt < pw)
    return FALSE;
  const char *after = strchr(pt + 5, ',');
  if (!after)
    return FALSE;
  *w = g_ascii_strtod(pw + 4, NULL);
  *t = g_ascii_strtod(pt + 5, NULL);
  g_string_assign(rest, "");
  g_string_append_len(rest, line, pw - line);
  g_string_append(rest, after);
  return TRUE;
}

/* Same rows, in the same order: decode ("c") rows exactly, feed events
 * (hold/send/spot/drop/gone) with their times within 0.2 s — offline the IQ
 * feed ticks the settle hold every 43 ms block, the tap replay every 100 ms
 * of tap time, as the live engine thread does. Prints the first difference. */
static gboolean rows_equiv(const char *a_path, const char *b_path, guint *n_out) {
  char *a = NULL, *b = NULL;
  if (!g_file_get_contents(a_path, &a, NULL, NULL) ||
      !g_file_get_contents(b_path, &b, NULL, NULL)) {
    g_free(a);
    g_free(b);
    return FALSE;
  }
  gchar **la = g_strsplit(a, "\n", -1), **lb = g_strsplit(b, "\n", -1);
  GString *ra = g_string_new(NULL), *rb = g_string_new(NULL);
  gboolean ok = g_strv_length(la) == g_strv_length(lb);
  if (!ok) {
    printf("       %u vs %u rows\n", g_strv_length(la), g_strv_length(lb));
  }
  guint i = 0;
  for (; ok && la[i]; i++) {
    if (g_str_has_prefix(la[i], "{\"ev\":\"c\"")) {
      ok = strcmp(la[i], lb[i]) == 0;
    } else if (la[i][0]) {
      double wa, ta, wb, tb;
      ok = row_split(la[i], &wa, &ta, ra) && row_split(lb[i], &wb, &tb, rb) &&
           strcmp(ra->str, rb->str) == 0 && fabs(ta - tb) <= 0.2 &&
           fabs(wa - wb) <= 0.2;
    }
    if (!ok) {
      printf("       row %u differs:\n       live   %s\n       replay %s\n", i,
             la[i], lb[i] ? lb[i] : "(none)");
    }
  }
  *n_out = i;
  g_string_free(ra, TRUE);
  g_string_free(rb, TRUE);
  g_strfreev(la);
  g_strfreev(lb);
  g_free(a);
  g_free(b);
  return ok;
}

/* Replay a tap through a fresh OFFLINE pipeline the way ionospotter-tap-replay
 * does (header → tap_begin, T → tap_text, R → tap_reset). */
static guint tap_replay(const char *tap, const char *tap_out, const char *rows_out,
                        SkimRbnFeed *f) {
  SkimPipelineConfig cfg = {
    .chan_bw_hz = 125.0, .rbn = f, .tap_path = tap_out, .gatelog_path = rows_out,
  };
  SkimPipeline *p = skim_pipeline_new(&cfg);
  GError *err = NULL;
  skim_pipeline_start_offline(p, &err);
  char *text = NULL;
  g_file_get_contents(tap, &text, NULL, NULL);
  gchar **lines = g_strsplit(text ? text : "", "\n", -1);
  guint n = 0;
  for (gchar **l = lines; *l; l++) {
    if (g_str_has_prefix(*l, "# skimmer tap v1")) {
      const char *ns = strstr(*l, "nslot=");
      skim_pipeline_tap_begin(p, 4096, ns ? (guint)atoi(ns + 6) : 0);
    } else if ((*l)[0] == 'T') {
      const char *bar = strchr(*l, '|'), *end = strrchr(*l, '|');
      gint64 t, w;
      guint ix, ct;
      double hz;
      SkimDecode d;
      memset(&d, 0, sizeof(d));
      char khz[32], wpm[32], snr[32], conf[32];
      if (sscanf(*l, "T %" G_GINT64_FORMAT " %" G_GINT64_FORMAT " %u %31s %31s %31s %31s %u",
                 &t, &w, &ix, khz, wpm, snr, conf, &ct) == 8 && bar && end > bar) {
        hz = g_ascii_strtod(khz, NULL);
        d.speed = g_ascii_strtod(wpm, NULL);
        d.snr_db = g_ascii_strtod(snr, NULL);
        d.confidence = g_ascii_strtod(conf, NULL);
        memcpy(d.text, bar + 1, MIN((gsize)(end - bar - 1), sizeof(d.text) - 1));
        skim_pipeline_tap_text(p, t, w, ix, hz, &d, ct != 0);
        n++;
      }
    } else if ((*l)[0] == 'C') {
      gint64 t, w;
      if (sscanf(*l, "C %" G_GINT64_FORMAT " %" G_GINT64_FORMAT, &t, &w) == 2) {
        skim_pipeline_tap_tick(p, t, w);
      }
    } else if ((*l)[0] == 'R') {
      gint64 t, w;
      gint ix;
      if (sscanf(*l, "R %" G_GINT64_FORMAT " %" G_GINT64_FORMAT " %d", &t, &w, &ix) == 3) {
        skim_pipeline_tap_reset(p, t, w, ix);
      }
    }
  }
  g_strfreev(lines);
  g_free(text);
  skim_pipeline_stop(p);
  skim_pipeline_free(p);
  return n;
}

/* --- pipeline station capture ------------------------------------------------------ */

static GMutex   c_lock;
static GString *c_stations;

static void on_station(const SkimStation *st, gpointer user) {
  (void)user;
  g_mutex_lock(&c_lock);
  if (!strstr(c_stations->str, st->call)) {
    g_string_append_printf(c_stations, "%s ", st->call);
  }
  g_mutex_unlock(&c_lock);
}

static void tap_cb(const char *call, const char *mode, double freq_hz, double snr_db,
                   double speed, const SkimRbnPhase *phase, gpointer user) {
  g_string_append_printf(user, "%s %s %.0f %.0f %.0f", call, mode, freq_hz, snr_db, speed);
  if (phase) { g_string_append_printf(user, " %+.0f/%+.0f", phase->gain_db, phase->gain_a_db); }   /* the test locale has a decimal comma */
  g_string_append_c(user, ';');
}

int main(void) {
  printf("=== RBN telnet feed gate (offline) ===\n");

  /* Run under a comma-decimal locale when one is available: the GTK app
   * inherits the user's LC_NUMERIC and a cs_CZ %8.1f once emitted
   * "14009,0" on the cluster wire — every parser dropped the lines
   * silently (live-caught 2026-07-19). The dialect requires the dot
   * regardless of locale; the checks below parse with g_ascii_strtod so
   * they stay honest either way. */
  const char *commas[] = { "cs_CZ.UTF-8", "cs_CZ", "de_DE.UTF-8", "fr_FR.UTF-8" };
  for (guint i = 0; i < G_N_ELEMENTS(commas); i++) {
    if (setlocale(LC_NUMERIC, commas[i])) {
      printf("    (LC_NUMERIC forced to %s)\n", commas[i]);
      break;
    }
  }

  /* -- feed units: handshake, line format, broadcast ----------------------------- */
  {
    GError *err = NULL;
    SkimRbnFeed *f = skim_rbn_feed_new("ok1br", 0, &err);
    check("feed starts on an ephemeral port", f && skim_rbn_feed_port(f) != 0);
    if (!f) {
      printf("       (%s)\n", err ? err->message : "?");
      return 1;
    }

    Cap *a = cap_new(skim_rbn_feed_port(f));
    check("telnet client connects", a != NULL);
    check("login prompt arrives", a && cap_wait(a, "Please enter your call:", 3000));
    cap_send(a, "aggr1\r\n");
    check("hello names the login (uppercased)",
          cap_wait(a, "Hello AGGR1", 3000));
    check("one client logged in", skim_rbn_feed_clients(f) == 1);

    /* the RBN Aggregator asks SKIMMER/SETT after its login for the bands */
    skim_rbn_feed_set_bands(f, NULL, "1800.0-1870.0,3500.0-3570.0");
    cap_send(a, "skimmer/sett\r\n");
    check("SKIMMER/SETT answers CW Skimmer Server's line",
          cap_wait(a, "SETT: vlNormal 1800.0-1870.0,3500.0-3570.0\r\n", 3000));
    check("SKIMMER/SETT keeps the client", skim_rbn_feed_clients(f) == 1);

    skim_rbn_feed_spot(f, "DL1ABC", "CW", 14025100.0, 25.0, 22.0);
    check("spot line arrives", cap_wait(a, "DL1ABC", 3000));
    char *line = cap_line(a, "DL1ABC");
    char spotter[24] = "", khzs[24] = "", call[16] = "", mode[8] = "",
         type[8] = "", zt[16] = "";
    double snr = 0, wpm = 0;
    /* The kHz field reads as a STRING + g_ascii_strtod: sscanf's %lf obeys
     * the forced comma locale and would mask a wrong separator. */
    int n = line ? sscanf(line, "DX de %23s %23s %15s %7s %lf dB %lf WPM %7s %15s",
                          spotter, khzs, call, mode, &snr, &wpm, type, zt)
                 : 0;
    printf("       line: %s\n", line ? line : "(none)");
    check("line parses as a cluster spot", n == 8);
    check("spotter is OK1BR-#:", g_strcmp0(spotter, "OK1BR-#:") == 0);
    check("frequency uses the DOT the dialect demands",
          line && strchr(line, ',') == NULL && strchr(khzs, '.') != NULL);
    check("frequency in kHz",
          fabs(g_ascii_strtod(khzs, NULL) - 14025.1) < 0.05);
    check("call, mode, snr, wpm carried",
          g_strcmp0(call, "DL1ABC") == 0 && g_strcmp0(mode, "CW") == 0 &&
          fabs(snr - 25) < 0.5 && fabs(wpm - 22) < 0.5);
    check("type is CQ, time is HHMMZ",
          g_strcmp0(type, "CQ") == 0 && strlen(zt) == 5 && zt[4] == 'Z' &&
          g_ascii_isdigit(zt[0]) && g_ascii_isdigit(zt[3]));
    g_free(line);

    Cap *b = cap_new(skim_rbn_feed_port(f));
    check("second client connects",
          b && cap_wait(b, "Please enter your call:", 3000));
    cap_send(b, "AGGR2\r\n");
    cap_wait(b, "Hello AGGR2", 3000);
    check("two clients logged in", skim_rbn_feed_clients(f) == 2);
    skim_rbn_feed_spot(f, "OK2XYZ", "CW", 7005500.0, 12.0, 30.0);
    check("both clients get the broadcast",
          cap_wait(a, "OK2XYZ", 3000) && cap_wait(b, "OK2XYZ", 3000));
    check("line counter counts written lines (1+2)",
          skim_rbn_feed_lines(f) == 3);

    cap_free(a);
    cap_free(b);
    gboolean gone = FALSE;
    for (int t = 0; t < 3000 && !gone; t += 20) {
      gone = skim_rbn_feed_clients(f) == 0;
      g_usleep(20 * 1000);
    }
    check("disconnected clients leave the count", gone);
    skim_rbn_feed_free(f);
  }

  /* -- a relay with a delay: the RBN's port beside the local feed ----------------- */
  {
    GError *err = NULL;
    SkimRbnFeed *f = skim_rbn_feed_new("OK1BR", 0, &err);
    SkimRbnFeed *r = skim_rbn_feed_new("OK1BR", 0, &err);
    skim_rbn_feed_set_delay(r, 2);
    skim_rbn_feed_set_relay(f, r);
    Cap *a = cap_new(skim_rbn_feed_port(f)), *b = cap_new(skim_rbn_feed_port(r));
    cap_wait(a, "Please enter your call:", 3000);
    cap_wait(b, "Please enter your call:", 3000);
    cap_send(a, "LOCAL\r\n");
    cap_send(b, "AGGR\r\n");
    cap_wait(a, "Hello LOCAL", 3000);
    cap_wait(b, "Hello AGGR", 3000);
    const gint64 t0 = g_get_monotonic_time();
    skim_rbn_feed_spot(f, "SP9DLY", "CW", 7012300.0, 18.0, 26.0);
    check("relay: the local feed has the line at once", cap_wait(a, "SP9DLY", 500));
    check("relay: the delayed port holds it (one waiting, nothing sent)",
          !cap_wait(b, "SP9DLY", 1000) && skim_rbn_feed_waiting(r) == 1 &&
          skim_rbn_feed_lines(r) == 0);
    const gboolean got = cap_wait(b, "SP9DLY", 3000);
    const double dt = (g_get_monotonic_time() - t0) / 1e6;
    printf("       relayed after %.2f s\n", dt);
    check("relay: … and sends it after the delay (2 s)", got && dt >= 1.95 && dt < 3.5);
    char *la = cap_line(a, "SP9DLY"), *lb = cap_line(b, "SP9DLY");
    check("relay: the same line, the time it was spotted", la && lb && strcmp(la, lb) == 0);
    check("relay: nothing waiting any more", skim_rbn_feed_waiting(r) == 0);
    g_free(la);
    g_free(lb);
    skim_rbn_feed_spot(f, "SP9END", "CW", 7012300.0, 18.0, 26.0);
    cap_free(a);
    cap_free(b);
    skim_rbn_feed_free(f);
    skim_rbn_feed_free(r);                     /* a held line dropped, no leak */
    check("relay: a feed freed with a line still held", TRUE);
  }

  /* -- FT8/FT4 lines: no speed, CQ or DE, the time where a CW line has it; never
   *    relayed to the RBN's port, the tap sees them ------------------------------- */
  {
    GError *err = NULL;
    SkimRbnFeed *f = skim_rbn_feed_new("OK1BR", 0, &err);
    SkimRbnFeed *r = skim_rbn_feed_new("OK1BR", 0, &err);
    skim_rbn_feed_set_relay(f, r);
    GString *tapped = g_string_new(NULL);
    skim_rbn_feed_set_tap(f, tap_cb, tapped);
    Cap *a = cap_new(skim_rbn_feed_port(f)), *b = cap_new(skim_rbn_feed_port(r));
    cap_wait(a, "Please enter your call:", 3000);
    cap_wait(b, "Please enter your call:", 3000);
    cap_send(a, "LOCAL\r\n");
    cap_send(b, "AGGR\r\n");
    cap_wait(a, "Hello LOCAL", 3000);
    cap_wait(b, "Hello AGGR", 3000);
    skim_rbn_feed_spot(f, "DL1CW", "CW", 14025100.0, 25.0, 22.0);
    skim_rbn_feed_spot_digital(f, "JA1FT", "FT8", 14075420.0, -12.0, TRUE);
    skim_rbn_feed_spot_digital(f, "VK2QSO", "FT4", 14081900.0, 3.0, FALSE);
    skim_rbn_feed_spot_digital(f, "W1JS", "JS8", 14079200.0, -21.0, TRUE);
    check("ft8: the lines arrive", cap_wait(a, "JA1FT", 3000) && cap_wait(a, "VK2QSO", 3000) &&
                                       cap_wait(a, "W1JS", 3000));
    char *cw = cap_line(a, "DL1CW"), *l8 = cap_line(a, "JA1FT"), *l4 = cap_line(a, "VK2QSO");
    printf("       %s\n       %s\n       %s\n", cw ? cw : "(none)", l8 ? l8 : "(none)",
           l4 ? l4 : "(none)");
    char sp[24] = "", khz[24] = "", call[16] = "", mode[8] = "", type[8] = "", zt[16] = "";
    double snr = 0;
    int n = l8 ? sscanf(l8, "DX de %23s %23s %15s %7s %lf dB %7s %15s", sp, khz, call, mode,
                        &snr, type, zt)
               : 0;
    check("ft8: DX de OK1BR-#: 14075.4 JA1FT FT8 -12 dB CQ HHMMZ",
          n == 7 && strcmp(sp, "OK1BR-#:") == 0 && fabs(g_ascii_strtod(khz, NULL) - 14075.4) < 0.05 &&
              strcmp(call, "JA1FT") == 0 && strcmp(mode, "FT8") == 0 && fabs(snr + 12) < 0.5 &&
              strcmp(type, "CQ") == 0 && strlen(zt) == 5 && zt[4] == 'Z');
    n = l4 ? sscanf(l4, "DX de %23s %23s %15s %7s %lf dB %7s %15s", sp, khz, call, mode, &snr,
                    type, zt)
           : 0;
    check("ft4: a station not calling CQ is DE", n == 7 && strcmp(mode, "FT4") == 0 &&
                                                     strcmp(type, "DE") == 0 && fabs(snr - 3) < 0.5);
    char *lj = cap_line(a, "W1JS");
    n = lj ? sscanf(lj, "DX de %23s %23s %15s %7s %lf dB %7s %15s", sp, khz, call, mode, &snr,
                    type, zt)
           : 0;
    check("js8: DX de OK1BR-#: 14079.2 W1JS JS8 -21 dB CQ HHMMZ, the CW line's length",
          n == 7 && strcmp(mode, "JS8") == 0 && strcmp(type, "CQ") == 0 && fabs(snr + 21) < 0.5 &&
              fabs(g_ascii_strtod(khz, NULL) - 14079.2) < 0.05 && cw && strlen(lj) == strlen(cw));
    g_free(lj);
    check("ft8: the time in the CW line's column, the same length",
          cw && l8 && strlen(cw) == strlen(l8) && strrchr(cw, 'Z') - cw == strrchr(l8, 'Z') - l8);
    check("ft8: the tap has them (speed 0)",
          strstr(tapped->str, "JA1FT FT8 14075420 -12 0;") != NULL &&
              strstr(tapped->str, "VK2QSO FT4 14081900 3 0;") != NULL);
    check("ft8: the RBN's port gets the CW line, not the FT8/FT4/JS8 ones",
          cap_wait(b, "DL1CW", 3000) && !cap_wait(b, "JA1FT", 500) && cap_count(b, "VK2QSO") == 0 &&
              cap_count(b, "W1JS") == 0);
    g_free(cw);
    g_free(l8);
    g_free(l4);
    cap_free(a);
    cap_free(b);
    skim_rbn_feed_free(f);
    skim_rbn_feed_free(r);
    g_string_free(tapped, TRUE);
  }

  /* -- the modes a feed writes (Settings → Feed, the matrix): the lines only —
   *    the tap and the relay get every spot; the relay has a mask of its own ---- */
  {
    GError *err = NULL;
    SkimRbnFeed *f = skim_rbn_feed_new("OK1BR", 0, &err);
    SkimRbnFeed *r = skim_rbn_feed_new("OK1BR", 0, &err);
    skim_rbn_feed_set_relay(f, r);
    skim_rbn_feed_set_modes(f, "CW,FT8, WSPR");          /* no RTTY, no FT4 on the telnet feed */
    skim_rbn_feed_set_modes(r, "RTTY");                  /* the RBN's port: RTTY only */
    GString *tapped = g_string_new(NULL);
    skim_rbn_feed_set_tap(f, tap_cb, tapped);
    Cap *a = cap_new(skim_rbn_feed_port(f)), *b = cap_new(skim_rbn_feed_port(r));
    cap_wait(a, "Please enter your call:", 3000);
    cap_wait(b, "Please enter your call:", 3000);
    cap_send(a, "LOCAL\r\n");
    cap_send(b, "AGGR\r\n");
    cap_wait(a, "Hello LOCAL", 3000);
    cap_wait(b, "Hello AGGR", 3000);
    skim_rbn_feed_spot(f, "DL1RT", "RTTY", 14085100.0, 20.0, 45.0);
    skim_rbn_feed_spot_digital(f, "VK2QSO", "FT4", 14081900.0, 3.0, FALSE);
    skim_rbn_feed_spot_digital(f, "JA1WS", "WSPR", 14097100.0, -21.0, FALSE);
    skim_rbn_feed_spot(f, "DL1CW", "CW", 14025100.0, 25.0, 22.0);
    check("modes: the telnet feed writes CW and WSPR (DE), not RTTY nor FT4",
          cap_wait(a, "DL1CW", 3000) && cap_count(a, "JA1WS") == 1 && cap_count(a, "DL1RT") == 0 &&
              cap_count(a, "VK2QSO") == 0);
    char *lw = cap_line(a, "JA1WS");
    check("modes: the WSPR line — WSPR -21 dB DE", lw && strstr(lw, "JA1WS") && strstr(lw, "WSPR -21 dB  DE"));
    if (lw) { printf("       %s\n", lw); }
    g_free(lw);
    check("modes: the tap still gets every spot (the page, the archive)",
          strstr(tapped->str, "DL1RT RTTY") && strstr(tapped->str, "VK2QSO FT4") && strstr(tapped->str, "JA1WS WSPR") &&
              strstr(tapped->str, "DL1CW CW"));
    check("modes: the RBN's port gets the RTTY the feed did not write, and not the CW its mask leaves out",
          cap_wait(b, "DL1RT", 3000) && !cap_wait(b, "DL1CW", 500));
    cap_free(a);
    cap_free(b);
    skim_rbn_feed_free(f);
    skim_rbn_feed_free(r);
    g_string_free(tapped, TRUE);
  }

  /* -- spots from other skimmers: cross-source dedup; a sink with a tap ------------ */
  {
    GError *err = NULL;
    SkimRbnFeed *f = skim_rbn_feed_new("OK1BR", 0, &err);
    Cap *a = cap_new(skim_rbn_feed_port(f));
    cap_wait(a, "Please enter your call:", 3000);
    cap_send(a, "LOCAL\r\n");
    cap_wait(a, "Hello LOCAL", 3000);
    skim_rbn_feed_spot(f, "DL1LOC", "CW", 14025000.0, 20.0, 25.0);           /* local */
    check("external: a call the feed sent 200 Hz off is dropped",
          !skim_rbn_feed_spot_external(f, "DL1LOC", "CW", 14025200.0, 18.0, 25.0));
    check("external: … the same call 2 kHz away is a new spot",
          skim_rbn_feed_spot_external(f, "DL1LOC", "CW", 14027000.0, 18.0, 25.0));
    check("external: a new call goes out", skim_rbn_feed_spot_external(f, "G4EXT", "CW",
                                                                     7012000.0, 9.0, 30.0));
    check("external: … and a second peer's copy of it is dropped",
          !skim_rbn_feed_spot_external(f, "G4EXT", "CW", 7012080.0, 11.0, 30.0));
    skim_rbn_feed_spot(f, "G4EXT", "CW", 7012000.0, 9.0, 30.0);       /* local, later */
    skim_rbn_feed_spot(f, "DL1LOC", "CW", 14025000.0, 20.0, 25.0);     /* local again */
    cap_wait(a, "G4EXT", 3000);
    g_usleep(300 * 1000);
    check("external: a local spot of a call a peer sent first is dropped; local re-spots "
          "of our own pass (DL1LOC 3×, G4EXT once)",
          cap_count(a, "DL1LOC") == 3 && cap_count(a, "G4EXT") == 1);
    check("external: three dropped, counted", skim_rbn_feed_dup_dropped(f) == 3);
    cap_free(a);
    skim_rbn_feed_free(f);

    SkimRbnFeed *sink = skim_rbn_feed_new_sink("OK1BR");
    GString *got = g_string_new(NULL);
    skim_rbn_feed_set_tap(sink, tap_cb, got);
    skim_rbn_feed_spot(sink, "SP2SNK", "RTTY", 14083500.0, 15.0, 45.0);
    check("sink: no port, the tap has the spot",
          skim_rbn_feed_port(sink) == 0 && strcmp(got->str, "SP2SNK RTTY 14083500 15 45;") == 0);
    g_string_truncate(got, 0);
    const SkimRbnPhase ph = { 2.0, -3.0, 1.0, 45.0, 0.25, TRUE, 1.0, NAN, FALSE, 0 };
    skim_rbn_feed_spot_phased(sink, "JA1PHS", "CW", 7012300.0, 18.0, 28.0, &ph);
    check("a phased band's spot: the tap has phasing's gain too",
          strcmp(got->str, "JA1PHS CW 7012300 18 28 +2/-3;") == 0);
    skim_rbn_feed_free(sink);
    g_string_free(got, TRUE);
  }

  /* -- the offline pipeline feeds the RBN: CQ-only, deduped, exact kHz ------------ */
  {
    build_band();
    GError *err = NULL;
    SkimRbnFeed *f = skim_rbn_feed_new("OK1BR", 0, &err);
    Cap *a = cap_new(skim_rbn_feed_port(f));
    cap_wait(a, "Please enter your call:", 3000);
    cap_send(a, "AGGR\r\n");
    cap_wait(a, "Hello AGGR", 3000);

    c_stations = g_string_new(NULL);
    SkimPipelineConfig cfg = {
      .chan_bw_hz = 125.0,
      .rbn        = f,                         /* rbn_min_score = default    */
    };
    SkimPipeline *p = skim_pipeline_new(&cfg);
    skim_pipeline_set_station_cb(p, on_station, NULL);
    check("offline pipeline starts", skim_pipeline_start_offline(p, &err));

    /* Two passes over the band: the second must be swallowed by the dedup.
     * Then quiet past the hold of a call the dictionary does not know (no
     * dictionary is loaded here, so that is every call). */
    for (int pass = 0; pass < 2; pass++) {
      for (guint off = 0; off + BLK <= g_band_frames; off += BLK) {
        skim_pipeline_feed(p, g_band + 2 * (gsize)off, BLK, RATE, CENTER);
      }
    }
    {
      GRand *qr = g_rand_new_with_seed(3);
      feed_quiet(p, qr, 65);
      g_rand_free(qr);
    }
    gboolean both = FALSE;
    for (int t = 0; t < 10000 && !both; t += 50) {   /* broadcast is async   */
      both = cap_count(a, "OK1BR") > 0 && cap_count(a, "DL1ABC") > 0;
      g_usleep(50 * 1000);
    }

    check("OK1BR reached the RBN sink", cap_count(a, "OK1BR") >= 1);
    check("DL1ABC reached the RBN sink", cap_count(a, "DL1ABC") >= 1);
    char *la = cap_line(a, "OK1BR"), *lb = cap_line(a, "DL1ABC");
    printf("       %s\n       %s\n", la ? la : "(none)", lb ? lb : "(none)");
    check("OK1BR at 7032.0 kHz", la && strstr(la, "7032.0") != NULL);
    check("DL1ABC at 7012.5 kHz", lb && strstr(lb, "7012.5") != NULL);
    g_free(la);
    g_free(lb);
    check("dedup: one line per call across two band passes",
          cap_count(a, "OK1BR") == 1 && cap_count(a, "DL1ABC") == 1);

    g_mutex_lock(&c_lock);
    gboolean snp_tracked = strstr(c_stations->str, "IK2ABC") != NULL;
    g_mutex_unlock(&c_lock);
    check("S&P station IK2ABC is tracked locally", snp_tracked);
    check("…but NEVER fed to the RBN (CQ-only etiquette)",
          cap_count(a, "IK2ABC") == 0);

    int bogus = 0;
    g_mutex_lock(&a->lock);
    char **lines = g_strsplit(a->rx->str, "\r\n", -1);
    for (char **l = lines; *l; l++) {
      if (!g_str_has_prefix(*l, "DX de"))
        continue;
      char spotter[24] = "", khzs[24] = "", spotted[16] = "";
      if (sscanf(*l, "DX de %23s %23s %15s", spotter, khzs, spotted) != 3 ||
          g_ascii_strtod(khzs, NULL) <= 0 ||
          (g_strcmp0(spotted, "OK1BR") != 0 &&
           g_strcmp0(spotted, "DL1ABC") != 0)) {
        bogus++;
        printf("       bogus RBN line: %s\n", *l);
      }
    }
    g_strfreev(lines);
    g_mutex_unlock(&a->lock);
    check("no unvalidated call ever hit the wire", bogus == 0);
    check("pipeline RBN counter matches (2)", skim_pipeline_rbn_spots(p) == 2);
    double pol_s = 0, pol_set = 0;
    guint pol_h = 0;
    double pol_fr = -1;
    skim_pipeline_rbn_policy(p, &pol_s, &pol_h, &pol_set, &pol_fr);
    check("default feed policy: 0.90, read twice, 8 s settle (60 s without a "
          "dictionary hit), read within 120 s",
          fabs(pol_s - 0.90) < 1e-9 && pol_h == 2 && fabs(pol_set - 8.0) < 1e-9 &&
          fabs(skim_pipeline_rbn_settle_nodict(p) - 60.0) < 1e-9 &&
          fabs(pol_fr - 120.0) < 1e-9);

    skim_pipeline_stop(p);
    skim_pipeline_free(p);
    cap_free(a);
    skim_rbn_feed_free(f);
    g_string_free(c_stations, TRUE);

    /* The same band tuned 30 kHz lower: OK1BR lands on 7002.0 kHz, DL1ABC
     * on 6982.5 — a receiver hears past the band edge, the feed must not. */
    printf("  band edge (the band 30 kHz lower: DL1ABC at 6982.5 kHz)\n");
    f = skim_rbn_feed_new("OK1BR", 0, &err);
    a = cap_new(skim_rbn_feed_port(f));
    cap_wait(a, "Please enter your call:", 3000);
    cap_send(a, "AGGR\r\n");
    cap_wait(a, "Hello AGGR", 3000);
    cfg.rbn = f;
    p = skim_pipeline_new(&cfg);
    check("offline pipeline starts (band edge)", skim_pipeline_start_offline(p, &err));
    for (int pass = 0; pass < 2; pass++) {        /* the settle needs time  */
      for (guint off = 0; off + BLK <= g_band_frames; off += BLK) {
        skim_pipeline_feed(p, g_band + 2 * (gsize)off, BLK, RATE, CENTER - 30000.0);
      }
    }
    {
      static float quiet[BLK * 2];             /* past the no-dictionary hold */
      GRand *qr = g_rand_new_with_seed(4);
      for (guint off = 0; off < 65 * RATE; off += BLK) {
        for (guint i = 0; i < BLK * 2; i++) { quiet[i] = (float)(0.005 * gauss(qr)); }
        skim_pipeline_feed(p, quiet, BLK, RATE, CENTER - 30000.0);
      }
      g_rand_free(qr);
    }
    for (int t = 0; t < 10000 && cap_count(a, "OK1BR") == 0; t += 50) {
      g_usleep(50 * 1000);
    }
    g_usleep(500 * 1000);                          /* DL1ABC is decoded too */
    char *le = cap_line(a, "OK1BR");
    check("band edge: OK1BR at 7002.0 kHz goes out",
          le && strstr(le, "7002.0") != NULL);
    g_free(le);
    check("band edge: DL1ABC at 6982.5 kHz (below 7000) never does",
          cap_count(a, "DL1ABC") == 0);
    skim_pipeline_stop(p);
    skim_pipeline_free(p);
    cap_free(a);
    skim_rbn_feed_free(f);
    g_free(g_band);
  }

  /* -- feed policy: one-off and torn calls stay off the wire --------------------- */
  {
    printf("  feed policy (one pass: SM7XYZ once, IZ3N YG torn, OK1BR control)\n");
    build_policy_band();
    /* the controls run with the RBN memo off (SKIM_RBN_MEMO=0): a kept
     * memo stops the same-frequency ghost by itself — checked below */
    g_setenv("SKIM_RBN_MEMO", "0", TRUE);
    PolicyOut old = policy_run(1, -1, -1, -1);         /* the old policy     */
    check("old policy: the band does carry both garbles (SM7XYZ, IZ3N out)",
          old.sm7xyz >= 1 && old.iz3n >= 1);
    check("old policy: the stale OK1BR comes back as a ghost spot",
          old.ok1br_ghost >= 1);
    PolicyOut bare = policy_run(0, 0, -1, -1);         /* no fresh, no fold  */
    check("hearings + settle alone do not stop the ghost",
          bare.ok1br_ghost >= 1);
    g_unsetenv("SKIM_RBN_MEMO");
    PolicyOut memo = policy_run(0, 0, -1, -1);         /* + the kept memo    */
    check("the RBN memo kept past the table stops it too (same frequency, "
          "inside the re-spot interval)", memo.ok1br_ghost == 0);
    PolicyOut now = policy_run(0, 0, 0, 0);            /* defaults (v0.6.0)  */
    check("defaults: the ghost of OK1BR (last read 140 s ago) stays off the "
          "wire", now.ok1br_ghost == 0);
    check("control OK1BR (read twice) reaches the wire", now.ok1br == 1);
    check("SM7XYZ read ONCE never reaches the wire", now.sm7xyz == 0);
    check("torn IZ3N is folded away while held — never on the wire",
          now.iz3n == 0);
    check("…and the whole call IZ3NYG goes out once", now.iz3nyg == 1);
    PolicyOut fr = policy_run(0, 0, 120, -1);          /* fresh, no fold     */
    check("fresh_s 120: OK1BR still goes out once, IZ3NYG once, no garble",
          fr.ok1br == 1 && fr.iz3nyg == 1 && fr.sm7xyz == 0 && fr.iz3n == 0);
    check("fresh_s 120: the ghost of OK1BR (last read 140 s ago) stays off "
          "the wire", fr.ok1br_ghost == 0);
  }

  /* -- the learned gate: shadow reports, on holds back ------------------------- */
  {
    printf("  learned gate (a model that scores every line below its threshold)\n");
    static const char LOW[] = "[gate]\nbias = -50\nthreshold = 0.5\n";
    GError *err = NULL;
    SkimFeedGate *g = skim_feed_gate_load_data(LOW, sizeof(LOW) - 1, "low", FALSE, &err);
    check("an ini in memory loads, with the id given",
          g && strcmp(skim_feed_gate_id(g), "low") == 0);
    char *dir = g_dir_make_tmp("skim-gate-on-XXXXXX", NULL);
    guint64 spots[2] = { 0 }, below[2] = { 0 };
    char *rows[2] = { NULL };
    for (guint on = 0; on < 2; on++) {
      char *rows_path = g_build_filename(dir, on ? "on.jsonl" : "shadow.jsonl", NULL);
      SkimRbnFeed *f = skim_rbn_feed_new("OK1BR", 0, &err);
      SkimPipelineConfig cfg = {
        .chan_bw_hz = 125.0, .rbn = f, .gatelog_path = rows_path,
        .feed_gate = g, .feed_gate_on = on, .band = "40m",
      };
      SkimPipeline *p = skim_pipeline_new(&cfg);
      skim_pipeline_start_offline(p, &err);
      for (guint off = 0; off + BLK <= g_pol_frames; off += BLK) {
        skim_pipeline_feed(p, g_pol + 2 * (gsize)off, BLK, RATE, CENTER);
      }
      GRand *rng = g_rand_new_with_seed(7);
      static float quiet[BLK * 2];
      for (guint off = 0; off < 65 * RATE; off += BLK) {
        for (guint i = 0; i < BLK * 2; i++) { quiet[i] = (float)(0.005 * gauss(rng)); }
        skim_pipeline_feed(p, quiet, BLK, RATE, CENTER);
      }
      g_rand_free(rng);
      skim_pipeline_stop(p);
      const char *id = skim_pipeline_feed_gate_stats(p, NULL, &spots[on], &below[on]);
      check(on ? "on: the pipeline names the shared gate" : "shadow: the pipeline names the shared gate",
            id && strcmp(id, "low") == 0);
      skim_pipeline_free(p);
      skim_rbn_feed_free(f);
      g_file_get_contents(rows_path, &rows[on], NULL, NULL);
      g_remove(rows_path);
      g_free(rows_path);
    }
    printf("       shadow: %" G_GUINT64_FORMAT " scored, %" G_GUINT64_FORMAT
           " below; on: %" G_GUINT64_FORMAT " scored, %" G_GUINT64_FORMAT " below\n",
           spots[0], below[0], spots[1], below[1]);
    check("shadow: every line is scored below and still goes on the wire",
          spots[0] > 0 && below[0] == spots[0] && rows[0] &&
          strstr(rows[0], "{\"ev\":\"spot\"") && !strstr(rows[0], "gate_drop"));
    check("on: the same lines are held back — none on the wire, each a gate_drop",
          spots[1] == spots[0] && below[1] == spots[1] && rows[1] &&
          !strstr(rows[1], "{\"ev\":\"spot\"") && strstr(rows[1], "{\"ev\":\"gate_drop\""));
    g_free(rows[0]);
    g_free(rows[1]);
    g_rmdir(dir);
    g_free(dir);
    skim_feed_gate_free(g);                    /* the last reference          */
  }

  /* -- learning logs: the decode tap replays to the same gate rows ------------- */
  {
    printf("  learning logs (policy band → tap + rows, tap replayed → rows again)\n");
    char *dir = g_dir_make_tmp("skim-gatelog-XXXXXX", NULL);
    char *tap1 = g_build_filename(dir, "tap1.log", NULL);
    char *rows1 = g_build_filename(dir, "rows1.jsonl", NULL);
    char *tap2 = g_build_filename(dir, "tap2.log", NULL);
    char *rows2 = g_build_filename(dir, "rows2.jsonl", NULL);
    GError *err = NULL;
    SkimRbnFeed *f = skim_rbn_feed_new("OK1BR", 0, &err);
    SkimPipelineConfig cfg = {
      .chan_bw_hz = 125.0, .rbn = f, .tap_path = tap1, .gatelog_path = rows1,
    };
    SkimPipeline *p = skim_pipeline_new(&cfg);
    skim_pipeline_start_offline(p, &err);
    for (guint off = 0; off + BLK <= g_pol_frames; off += BLK) {
      skim_pipeline_feed(p, g_pol + 2 * (gsize)off, BLK, RATE, CENTER);
    }
    GRand *rng = g_rand_new_with_seed(7);
    static float quiet[BLK * 2];
    for (guint off = 0; off < 65 * RATE; off += BLK) {   /* > both holds      */
      for (guint i = 0; i < BLK * 2; i++) { quiet[i] = (float)(0.005 * gauss(rng)); }
      skim_pipeline_feed(p, quiet, BLK, RATE, CENTER);
    }
    g_rand_free(rng);
    skim_pipeline_stop(p);
    skim_pipeline_free(p);

    char *rows = NULL;
    g_file_get_contents(rows1, &rows, NULL, NULL);
    check("gate rows: a decode row carries a station record and the hand gate's yes",
          rows && strstr(rows, "\"call\":\"OK1BR\"") && strstr(rows, "\"gate\":1"));
    check("gate rows: a candidate BELOW the 0.70 spot threshold is recorded too",
          rows && (strstr(rows, "\"sc\":0.55") || strstr(rows, "\"sc\":0.65")));
    check("gate rows: the feed's hold and its line on the wire are events",
          rows && strstr(rows, "{\"ev\":\"hold\"") && strstr(rows, "{\"ev\":\"spot\""));
    g_free(rows);

    const guint n = tap_replay(tap1, tap2, rows2, f);
    char *t1 = NULL, *t2 = NULL;
    g_file_get_contents(tap1, &t1, NULL, NULL);
    g_file_get_contents(tap2, &t2, NULL, NULL);
    check("tap replay: the replayed decodes write the tap back byte for byte",
          n > 0 && t1 && t2 && strcmp(t1, t2) == 0);
    guint nrows = 0;
    const gboolean same = rows_equiv(rows1, rows2, &nrows);
    printf("       %u decodes replayed, %u gate rows compared\n", n, nrows);
    check("tap replay: the same gate rows (feed events within 0.2 s)", same);
    g_free(t1);
    g_free(t2);
    skim_rbn_feed_free(f);
    char *files[] = { tap1, rows1, tap2, rows2 };
    for (guint i = 0; i < G_N_ELEMENTS(files); i++) {
      g_remove(files[i]);
      g_free(files[i]);
    }
    g_rmdir(dir);
    g_free(dir);
  }
  g_free(g_pol);

  printf("\n=== %d checks, %d failures ===\n%s\n", checks, fails,
         fails ? "FAIL" : "PASS — validated CQ spots flow to the RBN sink, "
                          "deduped and well-formed.");
  return fails ? 1 : 0;
}
