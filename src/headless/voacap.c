/* voacap.c — a VOACAP prediction from every DXCC to this station (voacap.h).
 *
 * One thread: it waits delay_s, then once a day (00:10 UTC, an hour after a
 * failure) makes sure the prediction is the one for this month, sunspot
 * number, locator and [voacap] parameters — from <state>/voacap/pred.bin
 * when that is it, else computed: a voacapl run a DXCC (the map's DXCC
 * points, dxcc.c), each in <state>/voacap/run (voacapl's --run-dir: the
 * system's itshfbc stays read-only), the results swapped in whole at the
 * end. NOAA SWPC's predicted SSN is fetched once a month (ssn.json kept
 * beside), never with anything of this station in the request.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "headless/voacap.h"

#include "headless/dxcc.h"
#include "headless/helper_run.h"
#include "headless/json.h"

#include <curl/curl.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <math.h>
#include <string.h>

#ifndef SKIMMER_VERSION
#define SKIMMER_VERSION "0"
#endif

const char *const SKIM_HD_VOACAP_BAND[SKIM_HD_VOACAP_NB] = {
  "160m", "80m", "60m", "40m", "30m", "20m", "17m", "15m", "12m", "10m",
};
/* each band's CW part — VOACAP's own range is 2–30 MHz: 1.83 MHz is computed
 * (its noise as at 2 MHz, pwrdb.for), the page says it is below the model */
const double SKIM_HD_VOACAP_MHZ[SKIM_HD_VOACAP_NB] = {
  1.83, 3.53, 5.36, 7.03, 10.12, 14.03, 18.08, 21.03, 24.90, 28.03,
};

#define NOAA_URL "https://services.swpc.noaa.gov/json/solar-cycle/predicted-solar-cycle.json"
#define ITSHFBC  "/usr/share/voacapl/itshfbc"
#define MAGIC    "IONOSPOTTER-VOACAP 2\n"
#define NEAR_KM  100.0     /* a DXCC point nearer than this: not a path */

/* ---- the parts --------------------------------------------------------------- */

gboolean skim_hd_voacap_locator(const char *loc, double *lat, double *lon) {
  if (!loc) { return FALSE; }
  const gsize n = strlen(loc);
  if (n != 4 && n != 6) { return FALSE; }
  const char a = g_ascii_toupper(loc[0]), b = g_ascii_toupper(loc[1]);
  if (a < 'A' || a > 'R' || b < 'A' || b > 'R' || !g_ascii_isdigit(loc[2]) || !g_ascii_isdigit(loc[3])) {
    return FALSE;
  }
  double lo = (a - 'A') * 20.0 - 180.0 + (loc[2] - '0') * 2.0;
  double la = (b - 'A') * 10.0 - 90.0 + (loc[3] - '0');
  if (n == 6) {
    const char c = g_ascii_toupper(loc[4]), d = g_ascii_toupper(loc[5]);
    if (c < 'A' || c > 'X' || d < 'A' || d > 'X') { return FALSE; }
    lo += ((c - 'A') + 0.5) / 12.0;
    la += ((d - 'A') + 0.5) / 24.0;
  } else {
    lo += 1.0;
    la += 0.5;
  }
  *lat = la;
  *lon = lo;
  return TRUE;
}

static double km_between(double la1, double lo1, double la2, double lo2) {
  const double r = G_PI / 180.0;
  const double c = sin(la1 * r) * sin(la2 * r) + cos(la1 * r) * cos(la2 * r) * cos((lo2 - lo1) * r);
  return 6371.0 * acos(CLAMP(c, -1.0, 1.0));
}

int skim_hd_voacap_variant(const char *path, const char *size) {
  const gboolean lp = path && g_ascii_strcasecmp(path, "lp") == 0;
  const int sz = size && g_ascii_strcasecmp(size, "s") == 0   ? SKIM_HD_VOACAP_SMALL
                 : size && g_ascii_strcasecmp(size, "b") == 0 ? SKIM_HD_VOACAP_BIG
                                                               : SKIM_HD_VOACAP_MEDIUM;
  return SKIM_HD_VOACAP_V(lp, sz);
}

/* VOACAP's cards are fixed columns (the run directory's voacapx.dat as
 * VOACAP for Windows writes it): a 10-character keyword, then its fields */
char *skim_hd_voacap_card(const char *tx_label, double tx_lat, double tx_lon,
                          double rx_lat, double rx_lon, const SkimHdVoacapConfig *c,
                          int year, int month, double ssn, int variant) {
  if (variant < 0 || variant >= SKIM_HD_VOACAP_NV) { variant = SKIM_HD_VOACAP_V(0, SKIM_HD_VOACAP_MEDIUM); }
  const gboolean lp = variant >= SKIM_HD_VOACAP_NS;
  const int size = variant % SKIM_HD_VOACAP_NS;
  GString *o = g_string_new(NULL);
  char lab[21];
  g_snprintf(lab, sizeof(lab), "%s", tx_label ? tx_label : "");
  for (char *p = lab; *p; p++) { if ((guchar)*p < 0x20 || (guchar)*p > 0x7e) { *p = ' '; } }
  /* the power at the transmitter in kW, its gain and ours folded in; a
   * small station 10 dB under, a big one 10 dB over */
  const double kw = MAX(c->power_w, 0.001) / 1000.0 *
                    pow(10.0, (c->gain_dbi + (size - SKIM_HD_VOACAP_MEDIUM) * SKIM_HD_VOACAP_SIZE_DB) / 10.0);
  g_string_append(o, "LINEMAX      55       number of lines-per-page\n");
  g_string_append(o, "COEFFS    CCIR\n");
  g_string_append(o, "TIME          1   24    1    1\n");
  g_string_append_printf(o, "MONTH     %5d%5.2f\n", year, (double)month);
  g_string_append_printf(o, "SUNSPOT   %5.1f\n", CLAMP(ssn, 0.0, 300.0));
  g_string_append_printf(o, "LABEL     %-20.20s%-20.20s\n", lab, "IONOSPOTTER");
  /* the path: S 0 short, L 1 long (voacapw's own card: a1, 1x, i5 = ipath−1) */
  g_string_append_printf(o, "CIRCUIT   %5.2f%c%9.2f%c%9.2f%c%9.2f%c  %c%6d\n",
                         fabs(tx_lat), tx_lat < 0 ? 'S' : 'N', fabs(tx_lon), tx_lon < 0 ? 'W' : 'E',
                         fabs(rx_lat), rx_lat < 0 ? 'S' : 'N', fabs(rx_lon), rx_lon < 0 ? 'W' : 'E',
                         lp ? 'L' : 'S', lp ? 1 : 0);
  g_string_append_printf(o, "SYSTEM    %4.0f.%4.0f.%5.2f%4.0f.%5.1f%5.2f%5.2f\n",
                         1.0, CLAMP(c->noise_dbw, 100.0, 200.0), CLAMP(c->min_angle, 0.1, 40.0), 90.0,
                         CLAMP(c->req_snr, -50.0, 99.9), 3.0, 0.1);
  g_string_append(o, "FPROB      1.00 1.00 1.00 0.00\n");
  g_string_append_printf(o, "ANTENNA       1    1    2   30     0.000[default/isotrope     ]  0.0%10.4f\n", kw);
  g_string_append(o, "ANTENNA       2    2    2   30     0.000[default/isotrope     ]  0.0    0.0000\n");
  g_string_append(o, "FREQUENCY ");
  for (guint b = 0; b < SKIM_HD_VOACAP_NB; b++) { g_string_append_printf(o, "%5.2f", SKIM_HD_VOACAP_MHZ[b]); }
  g_string_append(o, " 0.00\n");
  g_string_append(o, "METHOD       30    0\nEXECUTE\nQUIT\n");
  return g_string_free(o, FALSE);
}

/* a row's field i: 5 columns from column 6 (field 0 = the hour's MUF, 1–10
 * the bands); NAN when it is blank or "-" */
static double field(const char *line, gsize len, guint i) {
  const gsize a = 6 + 5 * (gsize)i;
  if (len < a + 5) { return NAN; }
  char f[6];
  memcpy(f, line + a, 5);
  f[5] = 0;
  g_strstrip(f);
  if (!*f || strcmp(f, "-") == 0) { return NAN; }
  char *end = NULL;
  const double v = g_ascii_strtod(f, &end);
  return end && *end == 0 ? v : NAN;
}

gboolean skim_hd_voacap_parse(const char *out, SkimHdVoacapPath *p) {
  memset(p->rel, 255, sizeof(p->rel));
  memset(p->snr, 0, sizeof(p->snr));
  memset(p->muf10, 0, sizeof(p->muf10));
  if (!out) { return FALSE; }
  int hour = -1;
  guint hours = 0;
  char **lines = g_strsplit(out, "\n", -1);
  for (char **l = lines; *l; l++) {
    char *line = *l;
    gsize len = strlen(line);
    while (len && (line[len - 1] == '\r' || line[len - 1] == ' ')) { line[--len] = 0; }
    if (len < 67) { continue; }
    const char *label = line + 66;
    while (*label == ' ') { label++; }
    if (strcmp(label, "FREQ") == 0) {
      /* the hour (1–24, 24 = 0 UTC) in columns 0–5, the MUF in field 0 */
      char hs[7];
      memcpy(hs, line, 6);
      hs[6] = 0;
      const double h = g_ascii_strtod(g_strstrip(hs), NULL);
      hour = h >= 1 && h <= 24 ? (int)lround(h) % 24 : -1;
      if (hour >= 0) {
        const double m = field(line, len, 0);
        p->muf10[hour] = isnan(m) ? 0 : (guint16)CLAMP(lround(m * 10), 0, 65535);
        hours++;
      }
    } else if (hour >= 0 && (strcmp(label, "REL") == 0 || strcmp(label, "SNR") == 0)) {
      const gboolean rel = label[0] == 'R';
      for (guint b = 0; b < SKIM_HD_VOACAP_NB; b++) {
        const double v = field(line, len, b + 1);
        if (isnan(v)) { continue; }
        if (rel) { p->rel[b][hour] = (guint8)CLAMP(lround(v * 100), 0, 100); }
        else { p->snr[b][hour] = (gint8)CLAMP(lround(v), -128, 127); }
      }
    }
  }
  g_strfreev(lines);
  return hours > 0;
}

double skim_hd_voacap_ssn_from_json(const char *json, int year, int month) {
  if (!json) { return -1; }
  char *pat = g_strdup_printf("\"time-tag\"\\s*:\\s*\"%04d-%02d\"\\s*,\\s*\"predicted_ssn\"\\s*:\\s*([0-9.]+)",
                              year, month);
  GRegex *re = g_regex_new(pat, 0, 0, NULL);
  GMatchInfo *mi = NULL;
  double ssn = -1;
  if (re && g_regex_match(re, json, 0, &mi)) {
    char *v = g_match_info_fetch(mi, 1);
    ssn = g_ascii_strtod(v, NULL);
    g_free(v);
  }
  if (mi) { g_match_info_free(mi); }
  if (re) { g_regex_unref(re); }
  g_free(pat);
  return ssn >= 0 && ssn <= 400 ? ssn : -1;
}

/* ---- the thread -------------------------------------------------------------- */

struct _SkimHdVoacap {
  SkimHdVoacapConfig c;
  char         *dir, *run, *exe, *itshfbc, *ssn_url;
  double        lat, lon;
  gboolean      located;
  GThread      *th;
  GMutex        mu;
  GCond         cond;
  gboolean      stop;
  GCancellable *cancel;
  /* the DXCCs (dxcc.c, fixed) */
  guint         n;
  /* under mu: what the page shows */
  SkimHdVoacapPath *path;     /* NV × n, NULL until a prediction is there */
  gboolean     *have;         /* NV × n: computed (not too near)          */
  double        ssn;
  char          ssn_from[8];  /* "noaa" / "config"                   */
  int           year, month;
  gint64        made;
  gboolean      busy;
  guint         done;
  char         *why;          /* why there is none (or is old); NULL */
  char         *key;          /* the prediction's key                */
};

static void set_why(SkimHdVoacap *v, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
static void set_why(SkimHdVoacap *v, const char *fmt, ...) {
  char *s = NULL;
  if (fmt) {
    va_list ap;
    va_start(ap, fmt);
    s = g_strdup_vprintf(fmt, ap);
    va_end(ap);
  }
  g_mutex_lock(&v->mu);
  const gboolean changed = g_strcmp0(s, v->why) != 0;
  g_free(v->why);
  v->why = s;
  g_mutex_unlock(&v->mu);
  if (changed && s) { g_message("voacap: %s", s); }
}

/* sleep until t (unix s) or the stop; TRUE = stopped */
static gboolean wait_until(SkimHdVoacap *v, gint64 t) {
  g_mutex_lock(&v->mu);
  while (!v->stop) {
    const gint64 now = g_get_real_time() / G_USEC_PER_SEC;
    if (now >= t) { break; }
    g_cond_wait_until(&v->cond, &v->mu, g_get_monotonic_time() + (t - now) * G_USEC_PER_SEC);
  }
  const gboolean s = v->stop;
  g_mutex_unlock(&v->mu);
  return s;
}

static size_t on_body(char *ptr, size_t size, size_t nmemb, void *user) {
  GString *b = user;
  const gsize n = size * nmemb;
  if (b->len + n > 1 << 20) { return 0; }     /* NOAA's file is ~15 kB */
  g_string_append_len(b, ptr, (gssize)n);
  return n;
}

/* GET url (https, or file:// for the gate) → its body; NULL and err */
static char *fetch(const char *url, char *err, gsize errsz) {
  CURL *h = curl_easy_init();
  if (!h) {
    g_strlcpy(err, "libcurl would not start", errsz);
    return NULL;
  }
  GString *b = g_string_new(NULL);
  char ua[96], cerr[CURL_ERROR_SIZE] = "";
  g_snprintf(ua, sizeof(ua), "ionospotter/%s", SKIMMER_VERSION);
  const char *protos = g_str_has_prefix(url, "file://") ? "file" : "https";
  curl_easy_setopt(h, CURLOPT_URL, url);
  curl_easy_setopt(h, CURLOPT_USERAGENT, ua);
  curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 15L);
  curl_easy_setopt(h, CURLOPT_TIMEOUT, 60L);
  curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(h, CURLOPT_MAXREDIRS, 3L);
  curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, protos);
  curl_easy_setopt(h, CURLOPT_REDIR_PROTOCOLS_STR, protos);
  curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, on_body);
  curl_easy_setopt(h, CURLOPT_WRITEDATA, b);
  curl_easy_setopt(h, CURLOPT_ERRORBUFFER, cerr);
  const CURLcode rc = curl_easy_perform(h);
  long status = 0;
  curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &status);
  curl_easy_cleanup(h);
  if (rc != CURLE_OK || (status && status != 200)) {
    if (rc != CURLE_OK) { g_strlcpy(err, *cerr ? cerr : curl_easy_strerror(rc), errsz); }
    else { g_snprintf(err, errsz, "HTTP %ld", status); }
    g_string_free(b, TRUE);
    return NULL;
  }
  return g_string_free(b, FALSE);
}

/* NOAA's file as the release had it (data/, renewed by tools/update-ssn.sh) */
#define BUILTIN "/ionospotter/data/swpc-predicted-solar-cycle.json"
static double builtin_ssn(int year, int month) {
  GBytes *b = g_resources_lookup_data(BUILTIN, G_RESOURCE_LOOKUP_FLAGS_NONE, NULL);
  if (!b) { return -1; }
  gsize n = 0;
  const char *d = g_bytes_get_data(b, &n);
  char *json = g_strndup(d, n);
  g_bytes_unref(b);
  const double ssn = skim_hd_voacap_ssn_from_json(json, year, month);
  g_free(json);
  return ssn;
}

/* the month's SSN: [voacap] ssn, else NOAA's — kept in ssn.json, fetched
 * when the kept one has not this month or is over 20 days old; NOAA out of
 * reach: the kept one, else the one built in (so a machine that never
 * reaches the internet has a prediction too); < 0 none */
double skim_hd_voacap_ssn(const char *dir, const char *url, int year, int month, char *from, gsize fromsz,
                          char **why) {
  *why = NULL;
  g_strlcpy(from, "noaa", fromsz);
  char *path = g_build_filename(dir, "ssn.json", NULL);
  char *kept = NULL;
  g_file_get_contents(path, &kept, NULL, NULL);
  double ssn = skim_hd_voacap_ssn_from_json(kept, year, month);
  GStatBuf st;
  const gboolean old = g_stat(path, &st) != 0 ||
                       g_get_real_time() / G_USEC_PER_SEC - (gint64)st.st_mtime > 20 * 86400;
  if (ssn < 0 || old) {
    char err[CURL_ERROR_SIZE + 32] = "";
    char *body = fetch(url ? url : NOAA_URL, err, sizeof(err));
    const double got = skim_hd_voacap_ssn_from_json(body, year, month);
    if (got >= 0) {
      g_file_set_contents(path, body, -1, NULL);
      ssn = got;
    } else if (ssn < 0 && (ssn = builtin_ssn(year, month)) >= 0) {
      g_strlcpy(from, "builtin", fromsz);
      g_message("voacap: NOAA SWPC: %s — the SSN built in, %.1f", body ? "the month not listed" : err, ssn);
    } else if (ssn < 0) {
      *why = g_strdup_printf("no sunspot number for %04d-%02d: NOAA SWPC %s, and the one built in does not reach it "
                             "(Settings → System → Propagation: a number of your own)", year, month,
                             body ? "does not list the month" : err);
    } else {
      g_message("voacap: NOAA SWPC: %s — the kept SSN %.1f stays", body ? "the month not listed" : err, ssn);
    }
    g_free(body);
  }
  g_free(kept);
  g_free(path);
  return ssn;
}

static double month_ssn(SkimHdVoacap *v, int year, int month, char *from, gsize fromsz) {
  if (v->c.ssn >= 0) {
    g_strlcpy(from, "config", fromsz);
    return v->c.ssn;
  }
  char *why = NULL;
  const double ssn = skim_hd_voacap_ssn(v->dir, v->ssn_url, year, month, from, fromsz, &why);
  if (why) {
    set_why(v, "%s", why);
    g_free(why);
  }
  return ssn;
}

static char *make_key(SkimHdVoacap *v, int year, int month, double ssn) {
  return g_strdup_printf("%s|%04d-%02d|%.1f|%.1f|%.1f|%.1f|%.2f|%.1f|%u|%d×%g", v->c.locator, year, month, ssn,
                         v->c.power_w, v->c.gain_dbi, v->c.noise_dbw, v->c.min_angle, v->c.req_snr, v->n,
                         SKIM_HD_VOACAP_NV, SKIM_HD_VOACAP_SIZE_DB);
}

static char *pred_path(SkimHdVoacap *v) { return g_build_filename(v->dir, "pred.bin", NULL); }

/* pred.bin: MAGIC, the key line, made, then a record a variant and DXCC
 * (variant by variant: its prefix in 16 bytes, have, the path) */
#define PFX_LEN 16
static void save(SkimHdVoacap *v, const char *key, gint64 made, const SkimHdVoacapPath *path,
                 const gboolean *have) {
  GString *o = g_string_new(MAGIC);
  g_string_append_printf(o, "%s\n%" G_GINT64_FORMAT "\n", key, made);
  for (guint j = 0; j < SKIM_HD_VOACAP_NV * v->n; j++) {
    const guint i = j % v->n;
    const char *p = NULL;
    skim_hd_dxcc_nth(i, &p, NULL, NULL, NULL);
    char pf[PFX_LEN] = { 0 };
    g_strlcpy(pf, p, sizeof(pf));
    g_string_append_len(o, pf, PFX_LEN);
    g_string_append_c(o, have[j] ? 1 : 0);
    g_string_append_len(o, (const char *)&path[j], sizeof(SkimHdVoacapPath));
  }
  char *fn = pred_path(v);
  GError *e = NULL;
  if (!g_file_set_contents(fn, o->str, (gssize)o->len, &e)) {
    g_warning("voacap: %s: %s", fn, e->message);
    g_error_free(e);
  }
  g_free(fn);
  g_string_free(o, TRUE);
}

/* the kept prediction when it is this key's: into path/have, *made */
static gboolean load(SkimHdVoacap *v, const char *key, SkimHdVoacapPath *path, gboolean *have, gint64 *made) {
  char *fn = pred_path(v), *d = NULL;
  gsize len = 0;
  gboolean ok = g_file_get_contents(fn, &d, &len, NULL);
  g_free(fn);
  if (!ok) { return FALSE; }
  ok = FALSE;
  const gsize ml = strlen(MAGIC), kl = strlen(key);
  if (len > ml + kl + 2 && memcmp(d, MAGIC, ml) == 0 && memcmp(d + ml, key, kl) == 0 && d[ml + kl] == '\n') {
    char *p = d + ml + kl + 1, *nl = memchr(p, '\n', len - (gsize)(p - d));
    if (nl) {
      *made = g_ascii_strtoll(p, NULL, 10);
      p = nl + 1;
      const gsize rec = PFX_LEN + 1 + sizeof(SkimHdVoacapPath);
      if ((gsize)(d + len - p) == rec * SKIM_HD_VOACAP_NV * v->n) {
        ok = TRUE;
        for (guint j = 0; j < SKIM_HD_VOACAP_NV * v->n && ok; j++, p += rec) {
          const char *pf = NULL;
          skim_hd_dxcc_nth(j % v->n, &pf, NULL, NULL, NULL);
          ok = strncmp(p, pf, PFX_LEN) == 0;
          have[j] = p[PFX_LEN] != 0;
          memcpy(&path[j], p + PFX_LEN + 1, sizeof(SkimHdVoacapPath));
        }
      }
    }
  }
  g_free(d);
  return ok;
}

/* one DXCC's run; FALSE when voacapl failed (its error in *e) */
static gboolean run_one(SkimHdVoacap *v, guint i, int var, int year, int month, double ssn,
                        SkimHdVoacapPath *out, GError **e) {
  const char *pf = NULL;
  double la = 0, lo = 0;
  skim_hd_dxcc_nth(i, &pf, NULL, &la, &lo);
  char *card = skim_hd_voacap_card(pf, la, lo, v->lat, v->lon, &v->c, year, month, ssn, var);
  char *in = g_build_filename(v->run, "voacapx.dat", NULL), *res = g_build_filename(v->run, "voacapx.out", NULL);
  g_unlink(res);
  gboolean ok = g_file_set_contents(in, card, -1, e);
  if (ok) {
    char *rd = g_strdup_printf("--run-dir=%s", v->run);
    const char *argv[] = { v->exe, "-s", rd, v->itshfbc, "voacapx.dat", "voacapx.out", NULL };
    char *so = NULL;
    ok = skim_hd_helper_run(argv, v->run, "voacapl", v->cancel, &so, e);
    g_free(so);
    g_free(rd);
  }
  char *text = NULL;
  if (ok && !g_file_get_contents(res, &text, NULL, e)) { ok = FALSE; }
  if (ok && !skim_hd_voacap_parse(text, out)) {
    g_set_error(e, G_IO_ERROR, G_IO_ERROR_FAILED, "voacapl wrote no prediction for %s", pf);
    ok = FALSE;
  }
  g_free(text);
  g_free(in);
  g_free(res);
  g_free(card);
  return ok;
}

/* make sure the prediction is this month's; FALSE = try again in an hour */
static gboolean refresh(SkimHdVoacap *v) {
  GDateTime *now = g_date_time_new_now_utc();
  const int year = g_date_time_get_year(now), month = g_date_time_get_month(now);
  g_date_time_unref(now);
  if (!v->exe) {
    g_free(v->exe);
    v->exe = g_find_program_in_path("voacapl");
  }
  if (!v->exe) {
    set_why(v, "voacapl is not installed — sudo apt install voacapl (Debian, Ubuntu)");
    return FALSE;
  }
  if (!g_file_test(v->itshfbc, G_FILE_TEST_IS_DIR)) {
    set_why(v, "no VOACAP data in %s — sudo apt install voacapl-data", v->itshfbc);
    return FALSE;
  }
  char from[8];
  const double ssn = month_ssn(v, year, month, from, sizeof(from));
  if (ssn < 0) { return FALSE; }
  char *key = make_key(v, year, month, ssn);
  g_mutex_lock(&v->mu);
  const gboolean same = v->path && g_strcmp0(v->key, key) == 0;
  g_mutex_unlock(&v->mu);
  if (same) {
    g_free(key);
    return TRUE;
  }
  const guint runs = SKIM_HD_VOACAP_NV * v->n;
  SkimHdVoacapPath *path = g_new0(SkimHdVoacapPath, runs);
  gboolean *have = g_new0(gboolean, runs);
  gint64 made = 0;
  gboolean ok = load(v, key, path, have, &made);
  if (!ok) {
    g_message("voacap: computing %u paths (%u DXCC, short and long, 3 station sizes; %04d-%02d, SSN %.1f) …",
              runs, v->n, year, month, ssn);
    g_mutex_lock(&v->mu);
    v->busy = TRUE;
    v->done = 0;
    g_mutex_unlock(&v->mu);
    const gint64 t0 = g_get_monotonic_time();
    guint failed = 0;
    ok = TRUE;
    /* the page's default first (the short path, a medium station) */
    for (guint j = 0; j < runs && ok; j++) {
      const int var = (int)((j / v->n + SKIM_HD_VOACAP_MEDIUM) % SKIM_HD_VOACAP_NV);
      const guint i = j % v->n, k = (guint)var * v->n + i;
      double la = 0, lo = 0;
      skim_hd_dxcc_nth(i, NULL, NULL, &la, &lo);
      memset(&path[k], 255, sizeof(path[k].rel));
      if (km_between(la, lo, v->lat, v->lon) >= NEAR_KM) {
        GError *e = NULL;
        have[k] = run_one(v, i, var, year, month, ssn, &path[k], &e);
        if (!have[k]) {
          if (g_error_matches(e, G_IO_ERROR, G_IO_ERROR_CANCELLED)) { ok = FALSE; }
          else if (++failed <= 3) { g_warning("voacap: %s", e ? e->message : "?"); }
          g_clear_error(&e);
        }
      }
      g_mutex_lock(&v->mu);
      v->done = j + 1;
      ok = ok && !v->stop;
      g_mutex_unlock(&v->mu);
    }
    if (ok && failed * 2 > runs) {
      set_why(v, "voacapl failed on %u of %u paths (the log says why)", failed, runs);
      ok = FALSE;
    }
    made = g_get_real_time() / G_USEC_PER_SEC;
    if (ok) {
      g_message("voacap: %u paths in %.1f s%s", runs, (g_get_monotonic_time() - t0) / 1e6,
                failed ? " (some failed)" : "");
      save(v, key, made, path, have);
    }
  }
  g_mutex_lock(&v->mu);
  v->busy = FALSE;
  if (ok) {
    g_free(v->path);
    g_free(v->have);
    v->path = path;
    v->have = have;
    path = NULL;
    have = NULL;
    g_free(v->key);
    v->key = g_strdup(key);
    v->ssn = ssn;
    g_strlcpy(v->ssn_from, from, sizeof(v->ssn_from));
    v->year = year;
    v->month = month;
    v->made = made;
    g_free(v->why);
    v->why = NULL;
  }
  g_mutex_unlock(&v->mu);
  g_free(path);
  g_free(have);
  g_free(key);
  return ok;
}

static gpointer thread_main(gpointer p) {
  SkimHdVoacap *v = p;
  if (wait_until(v, g_get_real_time() / G_USEC_PER_SEC + v->c.delay_s)) { return NULL; }
  for (;;) {
    const gboolean ok = refresh(v);
    const gint64 now = g_get_real_time() / G_USEC_PER_SEC;
    /* the next day's 00:10 UTC, or an hour after a failure */
    const gint64 next = ok ? (now / 86400 + 1) * 86400 + 600 : now + 3600;
    if (wait_until(v, next)) { break; }
  }
  return NULL;
}

SkimHdVoacap *skim_hd_voacap_new(const SkimHdVoacapConfig *c) {
  SkimHdVoacap *v = g_new0(SkimHdVoacap, 1);
  v->c = *c;
  v->c.state_dir = NULL;
  v->c.voacapl = v->c.itshfbc = v->c.ssn_url = NULL;
  g_mutex_init(&v->mu);
  g_cond_init(&v->cond);
  v->cancel = g_cancellable_new();
  v->n = skim_hd_dxcc_count();
  v->itshfbc = g_strdup(c->itshfbc ? c->itshfbc : ITSHFBC);
  v->ssn_url = g_strdup(c->ssn_url ? c->ssn_url : NOAA_URL);
  v->exe = c->voacapl ? g_strdup(c->voacapl) : g_find_program_in_path("voacapl");
  v->located = skim_hd_voacap_locator(c->locator, &v->lat, &v->lon);
  v->dir = g_build_filename(c->state_dir ? c->state_dir : g_get_user_state_dir(), "voacap", NULL);
  v->run = g_build_filename(v->dir, "run", NULL);
  if (g_mkdir_with_parents(v->run, 0755) != 0) {
    set_why(v, "cannot make %s", v->run);
  } else if (!v->located) {
    set_why(v, "no [station] locator (Settings → Station) — the prediction needs this station's place");
  } else if (!v->n) {
    set_why(v, "no DXCC list (the web resource is not built in)");
  } else {
    if (!v->exe) { set_why(v, "voacapl is not installed — sudo apt install voacapl (Debian, Ubuntu)"); }
    v->th = g_thread_new("skim-voacap", thread_main, v);
  }
  return v;
}

void skim_hd_voacap_free(SkimHdVoacap *v) {
  if (!v) { return; }
  g_mutex_lock(&v->mu);
  v->stop = TRUE;
  g_cond_broadcast(&v->cond);
  g_mutex_unlock(&v->mu);
  g_cancellable_cancel(v->cancel);
  if (v->th) { g_thread_join(v->th); }
  g_object_unref(v->cancel);
  g_mutex_clear(&v->mu);
  g_cond_clear(&v->cond);
  g_free(v->path);
  g_free(v->have);
  g_free(v->why);
  g_free(v->key);
  g_free(v->dir);
  g_free(v->run);
  g_free(v->exe);
  g_free(v->itshfbc);
  g_free(v->ssn_url);
  g_free(v);
}

/* ---- JSON -------------------------------------------------------------------- */

static void status_locked(SkimHdVoacap *v, GString *o) {
  g_string_append_printf(o, "{\"on\":%s,\"busy\":%s,\"done\":%u,\"n\":%u,\"dxcc\":%u,\"why\":",
                         v->path ? "true" : "false", v->busy ? "true" : "false", v->done,
                         SKIM_HD_VOACAP_NV * v->n, v->n);
  if (v->why) {
    g_string_append_c(o, '"');
    skim_json_append(o, v->why);
    g_string_append_c(o, '"');
  } else {
    g_string_append(o, "null");
  }
  if (v->path) {
    g_string_append_printf(o, ",\"ssn\":%.1f,\"ssn_from\":\"%s\",\"month\":\"%04d-%02d\",\"made\":%" G_GINT64_FORMAT,
                           v->ssn, v->ssn_from, v->year, v->month, v->made);
  }
  g_string_append_printf(o, ",\"power_w\":%g,\"gain_dbi\":%g,\"noise_dbw\":%g,\"req_snr\":%g,\"min_angle\":%g,"
                         "\"size_db\":%g,\"bands\":[",
                         v->c.power_w, v->c.gain_dbi, -v->c.noise_dbw, v->c.req_snr, v->c.min_angle,
                         SKIM_HD_VOACAP_SIZE_DB);
  for (guint b = 0; b < SKIM_HD_VOACAP_NB; b++) {
    g_string_append_printf(o, "%s\"%s\"", b ? "," : "", SKIM_HD_VOACAP_BAND[b]);
  }
  g_string_append(o, "]}");
}

char *skim_hd_voacap_status_json(SkimHdVoacap *v) {
  GString *o = g_string_new(NULL);
  g_mutex_lock(&v->mu);
  status_locked(v, o);
  g_mutex_unlock(&v->mu);
  return g_string_free(o, FALSE);
}

static int band_index(const char *band) {
  if (!band) { return -1; }
  /* a band's second segment (80m-2) is the band */
  const gsize n = strcspn(band, "-");
  for (int b = 0; b < SKIM_HD_VOACAP_NB; b++) {
    if (strlen(SKIM_HD_VOACAP_BAND[b]) == n && g_ascii_strncasecmp(band, SKIM_HD_VOACAP_BAND[b], n) == 0) {
      return b;
    }
  }
  return -1;
}

char *skim_hd_voacap_json(SkimHdVoacap *v, const char *band, int hour, const char *prefix, int variant) {
  GString *o = g_string_new(NULL);
  if (variant < 0 || variant >= SKIM_HD_VOACAP_NV) { variant = SKIM_HD_VOACAP_V(0, SKIM_HD_VOACAP_MEDIUM); }
  static const char *const SZ = "smb";
  const char *pv = variant >= SKIM_HD_VOACAP_NS ? "lp" : "sp";
  const char sv = SZ[variant % SKIM_HD_VOACAP_NS];
  g_mutex_lock(&v->mu);
  /* this variant's paths and have */
  const SkimHdVoacapPath *vpath = v->path ? v->path + (gsize)variant * v->n : NULL;
  const gboolean *vhave = v->have ? v->have + (gsize)variant * v->n : NULL;
  const int b = band_index(band);
  if (!v->path || (!prefix && (b < 0 || hour < 0 || hour > 23))) {
    status_locked(v, o);
  } else if (prefix) {
    guint i = 0;
    const char *pf = NULL, *name = NULL;
    double la = 0, lo = 0;
    for (; i < v->n; i++) {
      skim_hd_dxcc_nth(i, &pf, &name, &la, &lo);
      if (strcmp(pf, prefix) == 0) { break; }
    }
    if (i == v->n) {
      g_string_append(o, "{\"error\":\"no such DXCC\"}");
    } else {
      g_string_append(o, "{\"p\":\"");
      skim_json_append(o, pf);
      g_string_append(o, "\",\"name\":\"");
      skim_json_append(o, name);
      g_string_append_printf(o, "\",\"lat\":%.2f,\"lon\":%.2f,\"near\":%s,\"ssn\":%.1f,\"month\":\"%04d-%02d\",\"made\":%"
                             G_GINT64_FORMAT ",\"path\":\"%s\",\"size\":\"%c\",\"bands\":[",
                             la, lo, vhave[i] ? "false" : "true", v->ssn, v->year, v->month, v->made, pv, sv);
      for (guint k = 0; k < SKIM_HD_VOACAP_NB; k++) {
        g_string_append_printf(o, "%s\"%s\"", k ? "," : "", SKIM_HD_VOACAP_BAND[k]);
      }
      const SkimHdVoacapPath *p = &vpath[i];
      for (int w = 0; w < 2; w++) {
        g_string_append_printf(o, "],\"%s\":[", w ? "snr" : "rel");
        for (guint k = 0; k < SKIM_HD_VOACAP_NB; k++) {
          g_string_append_printf(o, "%s[", k ? "," : "");
          for (int h = 0; h < 24; h++) {
            const gboolean none = !vhave[i] || p->rel[k][h] > 100;
            if (none) { g_string_append_printf(o, "%snull", h ? "," : ""); }
            else { g_string_append_printf(o, "%s%d", h ? "," : "", w ? p->snr[k][h] : p->rel[k][h]); }
          }
          g_string_append_c(o, ']');
        }
      }
      g_string_append(o, "],\"muf\":[");
      for (int h = 0; h < 24; h++) {
        if (vhave[i]) { g_string_append_printf(o, "%s%.1f", h ? "," : "", p->muf10[h] / 10.0); }
        else { g_string_append_printf(o, "%snull", h ? "," : ""); }
      }
      g_string_append(o, "]}");
    }
  } else {
    g_string_append_printf(o, "{\"band\":\"%s\",\"hour\":%d,\"ssn\":%.1f,\"month\":\"%04d-%02d\",\"path\":\"%s\","
                           "\"size\":\"%c\",\"pts\":[",
                           SKIM_HD_VOACAP_BAND[b], hour, v->ssn, v->year, v->month, pv, sv);
    gboolean first = TRUE;
    for (guint i = 0; i < v->n; i++) {
      if (!vhave[i] || vpath[i].rel[b][hour] > 100) { continue; }
      const char *pf = NULL;
      double la = 0, lo = 0;
      skim_hd_dxcc_nth(i, &pf, NULL, &la, &lo);
      g_string_append_printf(o, "%s[\"", first ? "" : ",");
      skim_json_append(o, pf);
      g_string_append_printf(o, "\",%.2f,%.2f,%d,%d,%.1f]", la, lo, vpath[i].rel[b][hour], vpath[i].snr[b][hour],
                             vpath[i].muf10[hour] / 10.0);
      first = FALSE;
    }
    g_string_append(o, "]}");
  }
  g_mutex_unlock(&v->mu);
  return g_string_free(o, FALSE);
}
