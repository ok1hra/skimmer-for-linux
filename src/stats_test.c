/*
 * ionospotter-stats-test — the 7-day history (src/headless/stats.h).
 *
 * Records land in their minute's slot and come back out of /stats.json
 * summed or averaged per bucket; the file survives a reopen, with the bands
 * matched by name when the config re-orders, adds or drops them; a file of
 * another size starts a fresh ring instead of being misread; a version 1
 * file (before the CPU split), a version 3 file (before the CPU
 * temperature), a version 4 file (before the thermal pauses) and a version 5
 * file (before FT8 and the helpers' CPU: two modes) are carried over; the
 * temperature keeps each bucket's peak, a pause its share; FT8 is a mode of
 * its own.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include <glib.h>
#include <glib/gstdio.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "headless/stats.h"

enum { SM4 = 6 };                   /* versions 1–4's band metrics */
enum { OM = 2 };                    /* versions 1–5's modes: CW, RTTY */
enum { OB = 8 };                    /* versions 1–7's bands */
enum { G7 = 9 };                    /* versions 6–7's global metrics */
enum { SM7 = 7 };                   /* versions 5–10's band metrics */

static int fails, checks;
static void check(const char *what, int ok) {
  checks++;
  if (!ok) { fails++; }
  printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
}

static SkimStatsMinute minute_of(float spots20, float spots40, float active20, float snr20) {
  SkimStatsMinute m;
  for (guint b = 0; b < SKIM_STATS_BANDS; b++)
    for (guint k = 0; k < SKIM_STATS_MODES; k++)
      for (guint j = 0; j < SKIM_SM_N; j++) m.band[b][k][j] = NAN;
  for (guint j = 0; j < SKIM_SG_N; j++) m.glob[j] = 0;
  m.band[0][0][SKIM_SM_SPOTS] = spots20;
  m.band[0][0][SKIM_SM_ACTIVE] = active20;
  m.band[0][0][SKIM_SM_SNR] = snr20;
  m.band[1][0][SKIM_SM_SPOTS] = spots40;
  m.band[1][0][SKIM_SM_ACTIVE] = 1;
  m.glob[SKIM_SG_CPU] = 40;
  m.glob[SKIM_SG_STREAMING] = 1;
  return m;
}

/* The value list of "key":{ … "band":[…] } in a stats JSON, as text. */
static char *series_of(const char *json, const char *metric, const char *band) {
  char *k = g_strdup_printf("\"%s\":{", metric);
  const char *m = strstr(json, k);
  g_free(k);
  if (!m) { return NULL; }
  char *bk = g_strdup_printf("\"%s\":[", band);
  const char *b = strstr(m, bk);
  const gsize skip = strlen(bk);
  g_free(bk);
  if (!b) { return NULL; }
  const char *e = strchr(b, ']');
  return g_strndup(b + skip, (gsize)(e - b - skip));
}

int main(void) {
  char *dir = g_dir_make_tmp("skim-stats-XXXXXX", NULL);
  char *path = g_build_filename(dir, "sub", "stats.bin", NULL);
  const gint64 now = 29000000;                  /* a unix minute, 6-aligned */

  printf("== records and buckets\n");
  {
    const char *bands[] = { "20m", "40m" };
    SkimStats *s = skim_stats_open(path, bands, 2);
    /* the last six minutes: 20 m spots 1..6, SNR 10..15; none before */
    for (int i = 0; i < 6; i++) {
      SkimStatsMinute m = minute_of((float)(i + 1), 2, (float)(10 + i), (float)(10 + i));
      skim_stats_put(s, now - 5 + i, &m);
    }
    char *j = skim_stats_json(s, now, 1, 3);   /* 1 h in 3-minute buckets */
    check("1 h in 3-minute buckets: n 20, step 3, both bands",
          strstr(j, "\"step_min\":3,\"n\":20,\"res_min\":1,") &&
          strstr(j, "\"bands\":[\"20m\",\"40m\"]"));
    char *fr = g_strdup_printf("\"first\":%" G_GINT64_FORMAT ",", (now - 5 - (now - 5) % 60) * 60);
    check("the oldest record is named (for a time slider)", strstr(j, fr) != NULL);
    g_free(fr);
    char *sp = series_of(j, "spots", "20m");
    check("counts are summed per bucket, empty buckets null (… null,6,15)",
          sp && g_str_has_suffix(sp, "null,null,6,15") && g_str_has_prefix(sp, "null,"));
    char *ac = series_of(j, "active", "20m");
    check("levels are averaged (… 11,14)", ac && g_str_has_suffix(ac, ",11,14"));
    char *sn = series_of(j, "snr", "20m");
    check("SNR is averaged too (… 11,14)", sn && g_str_has_suffix(sn, ",11,14"));
    check("no RTTY recorded: rtty is null, nor FT8, nor JS8", strstr(j, "\"rtty\":null") &&
          strstr(j, "\"ft8\":null") && strstr(j, "\"js8\":null"));
    check("global series present", strstr(j, "\"global\":{\"cpu\":[") != NULL);
    g_free(sp); g_free(ac); g_free(sn); g_free(j);
    char *auto_j = skim_stats_json(s, now, 168, 0);
    check("7 days at the automatic step: 14-minute buckets, 720 of them",
          strstr(auto_j, "\"step_min\":14,\"n\":720") != NULL);
    g_free(auto_j);
    skim_stats_free(s);                          /* saves                    */
    check("saved on free (directory created)", g_file_test(path, G_FILE_TEST_EXISTS));
  }

  printf("== saving writes the new minutes in place\n");
  {
    const char *bands[] = { "20m", "40m" };
    GStatBuf a, b;
    g_stat(path, &a);
    SkimStats *s = skim_stats_open(path, bands, 2);
    SkimStatsMinute m = minute_of(42, 0, 1, 1);
    skim_stats_put(s, now + 1, &m);
    GError *err = NULL;
    check("saved", skim_stats_save(s, &err));
    g_stat(path, &b);
    check("… into the same file (same inode, same size) — not a rewrite",
          a.st_ino == b.st_ino && a.st_size == b.st_size);
    char *j = skim_stats_json(s, now + 1, 1, 60);
    skim_stats_free(s);
    s = skim_stats_open(path, bands, 2);
    char *j2 = skim_stats_json(s, now + 1, 1, 60);
    check("… and reopened, the history is the same (the new minute in it)",
          strcmp(j, j2) == 0 && strstr(j2, "\"20m\":[63]"));
    g_free(j);
    g_free(j2);
    skim_stats_free(s);
  }

  printf("== reopened with the bands re-ordered, one added, one dropped\n");
  {
    const char *bands[] = { "15m", "20m" };
    SkimStats *s = skim_stats_open(path, bands, 2);
    char *j = skim_stats_json(s, now, 1, 3);
    char *sp20 = series_of(j, "spots", "20m"), *sp15 = series_of(j, "spots", "15m");
    check("20 m keeps its history in its new column", sp20 && g_str_has_suffix(sp20, ",6,15"));
    check("15 m starts empty", sp15 && !strstr(sp15, "6") && g_str_has_prefix(sp15, "null"));
    check("40 m is gone from the answer", !strstr(j, "\"40m\""));
    g_free(sp20); g_free(sp15); g_free(j);
    skim_stats_free(s);
  }

  printf("== a version 1 file (no CPU split)\n");
  {
    /* stats.c's version 1 layout, written by hand */
    typedef struct {
      char    magic[8];
      guint32 version, minutes, bands, modes, sm_n, sg_n;
      char    names[OB][16];
    } H1;
    typedef struct {
      gint64 minute;
      float  band[OB][OM][SM4];
      float  glob[5];
    } S1;
    const gsize len = sizeof(H1) + SKIM_STATS_MINUTES * sizeof(S1);
    char *buf = g_malloc0(len);
    H1 *h = (H1 *)buf;
    memcpy(h->magic, "SKIMSTAT", 8);
    h->version = 1;
    h->minutes = SKIM_STATS_MINUTES;
    h->bands = OB;
    h->modes = OM;
    h->sm_n = SM4;
    h->sg_n = 5;
    g_strlcpy(h->names[0], "20m", 16);
    S1 *sl = (S1 *)(buf + sizeof(H1));
    for (guint i = 0; i < SKIM_STATS_MINUTES; i++) {
      for (guint b = 0; b < OB; b++)
        for (guint k = 0; k < OM; k++)
          for (guint j = 0; j < SM4; j++) sl[i].band[b][k][j] = NAN;
      for (guint j = 0; j < 5; j++) sl[i].glob[j] = NAN;
    }
    S1 *one = &sl[now % SKIM_STATS_MINUTES];
    one->minute = now;
    one->band[0][0][SKIM_SM_SPOTS] = 7;
    one->glob[SKIM_SG_CPU] = 123;
    one->glob[SKIM_SG_RADIO] = 2;
    g_file_set_contents(path, buf, (gssize)len, NULL);
    g_free(buf);
    const char *bands[] = { "20m" };
    SkimStats *s = skim_stats_open(path, bands, 1);
    char *j = skim_stats_json(s, now, 1, 60);
    check("its spots and CPU carried over",
          strstr(j, "\"spots\":{\"20m\":[7]}") && strstr(j, "\"cpu\":[123]") &&
          strstr(j, "\"radio\":[2]"));
    check("… the CPU split empty (null)",
          strstr(j, "\"cpu_cw\":[null]") && strstr(j, "\"cpu_rtty\":[null]"));
    g_free(j);
    SkimStatsMinute m = minute_of(1, 1, 1, 1);
    m.glob[SKIM_SG_CPU_CW] = 80;
    m.glob[SKIM_SG_CPU_RTTY] = 20;
    skim_stats_put(s, now + 1, &m);
    skim_stats_free(s);                          /* written as this version  */
    s = skim_stats_open(path, bands, 1);
    j = skim_stats_json(s, now + 1, 2, 120);    /* one bucket: both minutes */
    char *jt = skim_stats_json(s, now, 720, 0);
    check("its week merged into the coarser rings (the old minute's 7 + the new one's 1)",
          strstr(jt, "\"res_min\":15") && strstr(jt, "\"20m\":[null") && strstr(jt, ",8]") != NULL);
    g_free(jt);
    check("saved as this version and read back: the old minute and the split",
          strstr(j, "\"cpu\":[81.5]") && strstr(j, "\"cpu_cw\":[80]") &&
          strstr(j, "\"cpu_rtty\":[20]") && strstr(j, "\"spots\":{\"20m\":[8]}"));
    g_free(j);
    skim_stats_free(s);
  }

  printf("== a version 3 file (the rings, no CPU temperature)\n");
  {
    /* stats.c's version 3 layout, written by hand: three rings of slots */
    typedef struct {
      char    magic[8];
      guint32 version, minutes, bands, modes, sm_n, sg_n;
      char    names[OB][16];
      guint32 ntier, tier_res[3], tier_len[3], pad;
    } H3;
    enum { G3 = 7, N3 = OB * OM * SM4 + G3 };
    typedef struct {
      gint64 start;
      float  band[OB][OM][SM4];
      float  glob[G3];
      guint8 n[N3];
    } S3;
    const guint res[3] = { 1, 15, 60 }, tl[3] = { SKIM_STATS_MINUTES, 90 * 24 * 4, 2 * 365 * 24 };
    gsize len = sizeof(H3);
    for (int t = 0; t < 3; t++) { len += tl[t] * sizeof(S3); }
    char *buf = g_malloc0(len);
    H3 *h = (H3 *)buf;
    memcpy(h->magic, "SKIMSTAT", 8);
    h->version = 3;
    h->bands = OB;
    h->modes = OM;
    h->sm_n = SM4;
    h->sg_n = G3;
    h->ntier = 3;
    for (int t = 0; t < 3; t++) { h->tier_res[t] = res[t]; h->tier_len[t] = tl[t]; }
    g_strlcpy(h->names[0], "20m", 16);
    gsize off = sizeof(H3);
    for (int t = 0; t < 3; t++) {
      S3 *sl = (S3 *)(buf + off);
      for (guint i = 0; i < tl[t]; i++) {
        for (guint b = 0; b < OB; b++)
          for (guint k = 0; k < OM; k++)
            for (guint j = 0; j < SM4; j++) sl[i].band[b][k][j] = NAN;
        for (guint j = 0; j < G3; j++) sl[i].glob[j] = NAN;
      }
      /* the minute now, in each ring's slot that holds it */
      S3 *one = &sl[(now / res[t]) % tl[t]];
      one->start = now - now % res[t];
      one->band[0][0][SKIM_SM_SPOTS] = 9;
      one->n[SKIM_SM_SPOTS] = 1;
      one->glob[SKIM_SG_CPU] = 55;
      one->n[OB * OM * SM4 + SKIM_SG_CPU] = 1;
      one->glob[SKIM_SG_CPU_RTTY] = 11;
      one->n[OB * OM * SM4 + SKIM_SG_CPU_RTTY] = 1;
      off += tl[t] * sizeof(S3);
    }
    g_file_set_contents(path, buf, (gssize)len, NULL);
    g_free(buf);
    const char *bands[] = { "20m" };
    SkimStats *s = skim_stats_open(path, bands, 1);
    char *j = skim_stats_json(s, now, 1, 60);
    check("its spots, CPU and split carried over",
          strstr(j, "\"spots\":{\"20m\":[9]}") && strstr(j, "\"cpu\":[55]") &&
          strstr(j, "\"cpu_rtty\":[11]"));
    check("… the CPU temperature empty (null)", strstr(j, "\"cpu_temp\":[null]") != NULL);
    g_free(j);
    j = skim_stats_json(s, now, 720, 0);
    check("… in the 15-minute ring too", strstr(j, "\"res_min\":15") && strstr(j, ",9]"));
    g_free(j);
    /* the temperature: a bucket keeps its hottest minute */
    const float temps[] = { 50, 71.5f, 60 };
    for (int i = 0; i < 3; i++) {
      SkimStatsMinute m = minute_of(1, 0, 1, 1);
      m.glob[SKIM_SG_CPU_TEMP] = temps[i];
      skim_stats_put(s, now + 1 + i, &m);
    }
    skim_stats_free(s);                          /* written as this version  */
    s = skim_stats_open(path, bands, 1);
    j = skim_stats_json(s, now + 3, 1, 60);
    check("saved as this version: the old minute kept, the temperature's peak per bucket (71.5)",
          strstr(j, "\"spots\":{\"20m\":[12]}") && strstr(j, "\"cpu_temp\":[71.5]"));
    g_free(j);
    skim_stats_free(s);
    char *keep = g_strconcat(path, ".v3", NULL);
    GStatBuf kb;
    check("… the version 3 file kept beside it, as it was (for an older build)",
          g_stat(keep, &kb) == 0 && (gsize)kb.st_size == len);
    g_remove(keep);
    g_free(keep);
  }

  printf("== a version 4 file (no thermal pauses)\n");
  {
    /* stats.c's version 3 layout, written by hand: three rings of slots */
    typedef struct {
      char    magic[8];
      guint32 version, minutes, bands, modes, sm_n, sg_n;
      char    names[OB][16];
      guint32 ntier, tier_res[3], tier_len[3], pad;
    } H3;
    enum { G3 = 8, N3 = OB * OM * SM4 + G3 };
    typedef struct {
      gint64 start;
      float  band[OB][OM][SM4];
      float  glob[G3];
      guint8 n[N3];
    } S3;
    const guint res[3] = { 1, 15, 60 }, tl[3] = { SKIM_STATS_MINUTES, 90 * 24 * 4, 2 * 365 * 24 };
    gsize len = sizeof(H3);
    for (int t = 0; t < 3; t++) { len += tl[t] * sizeof(S3); }
    char *buf = g_malloc0(len);
    H3 *h = (H3 *)buf;
    memcpy(h->magic, "SKIMSTAT", 8);
    h->version = 4;
    h->bands = OB;
    h->modes = OM;
    h->sm_n = SM4;
    h->sg_n = G3;
    h->ntier = 3;
    for (int t = 0; t < 3; t++) { h->tier_res[t] = res[t]; h->tier_len[t] = tl[t]; }
    g_strlcpy(h->names[0], "20m", 16);
    gsize off = sizeof(H3);
    for (int t = 0; t < 3; t++) {
      S3 *sl = (S3 *)(buf + off);
      for (guint i = 0; i < tl[t]; i++) {
        for (guint b = 0; b < OB; b++)
          for (guint k = 0; k < OM; k++)
            for (guint j = 0; j < SM4; j++) sl[i].band[b][k][j] = NAN;
        for (guint j = 0; j < G3; j++) sl[i].glob[j] = NAN;
      }
      /* the minute now, in each ring's slot that holds it */
      S3 *one = &sl[(now / res[t]) % tl[t]];
      one->start = now - now % res[t];
      one->band[0][0][SKIM_SM_SPOTS] = 9;
      one->n[SKIM_SM_SPOTS] = 1;
      one->glob[SKIM_SG_CPU] = 55;
      one->n[OB * OM * SM4 + SKIM_SG_CPU] = 1;
      one->glob[SKIM_SG_CPU_RTTY] = 11;
      one->n[OB * OM * SM4 + SKIM_SG_CPU_RTTY] = 1;
      off += tl[t] * sizeof(S3);
    }
    g_file_set_contents(path, buf, (gssize)len, NULL);
    g_free(buf);
    const char *bands[] = { "20m" };
    SkimStats *s = skim_stats_open(path, bands, 1);
    char *j = skim_stats_json(s, now, 1, 60);
    check("its spots, CPU and split carried over",
          strstr(j, "\"spots\":{\"20m\":[9]}") && strstr(j, "\"cpu\":[55]") &&
          strstr(j, "\"cpu_rtty\":[11]"));
    check("… the thermal pauses empty (null)", strstr(j, "\"thermal\":{\"20m\":[null]}") != NULL);
    g_free(j);
    j = skim_stats_json(s, now, 720, 0);
    check("… in the 15-minute ring too", strstr(j, "\"res_min\":15") && strstr(j, ",9]"));
    g_free(j);
    /* the temperature: a bucket keeps its hottest minute */
    const float temps[] = { 50, 71.5f, 60 };
    for (int i = 0; i < 3; i++) {
      SkimStatsMinute m = minute_of(1, 0, 1, 1);
      m.glob[SKIM_SG_CPU_TEMP] = temps[i];
      m.band[0][0][SKIM_SM_THERMAL] = i == 2 ? 1.0f : 0.0f;  /* paused the last minute */
      skim_stats_put(s, now + 1 + i, &m);
    }
    skim_stats_free(s);                          /* written as this version  */
    s = skim_stats_open(path, bands, 1);
    j = skim_stats_json(s, now + 3, 1, 60);
    check("saved as this version: the old minute kept, the temperature's peak per bucket (71.5)",
          strstr(j, "\"spots\":{\"20m\":[12]}") && strstr(j, "\"cpu_temp\":[71.5]"));
    check("… the thermal pauses: the share of the bucket (1 of 3 minutes)",
          strstr(j, "\"thermal\":{\"20m\":[0.3333]}") != NULL);
    g_free(j);
    skim_stats_free(s);
    char *keep = g_strconcat(path, ".v4", NULL);
    GStatBuf kb;
    check("… the version 4 file kept beside it, as it was (for an older build)",
          g_stat(keep, &kb) == 0 && (gsize)kb.st_size == len);
    g_remove(keep);
    g_free(keep);
  }

  printf("== a version 5 file (CW and RTTY only, no helpers' CPU)\n");
  {
    typedef struct {
      char    magic[8];
      guint32 version, minutes, bands, modes, sm_n, sg_n;
      char    names[OB][16];
      guint32 ntier, tier_res[3], tier_len[3], pad;
    } H5;
    enum { G5 = 8, SM5 = 7, N5 = OB * OM * SM5 + G5 };
    typedef struct {
      gint64 start;
      float  band[OB][OM][SM5];
      float  glob[G5];
      guint8 n[N5];
    } S5;
    const guint res[3] = { 1, 15, 60 }, tl[3] = { SKIM_STATS_MINUTES, 90 * 24 * 4, 2 * 365 * 24 };
    gsize len = sizeof(H5);
    for (int t = 0; t < 3; t++) { len += tl[t] * sizeof(S5); }
    char *buf = g_malloc0(len);
    H5 *h = (H5 *)buf;
    memcpy(h->magic, "SKIMSTAT", 8);
    h->version = 5;
    h->bands = OB;
    h->modes = OM;
    h->sm_n = SM5;
    h->sg_n = G5;
    h->ntier = 3;
    for (int t = 0; t < 3; t++) { h->tier_res[t] = res[t]; h->tier_len[t] = tl[t]; }
    g_strlcpy(h->names[0], "20m", 16);
    g_strlcpy(h->names[1], "40m", 16);
    gsize off = sizeof(H5);
    for (int t = 0; t < 3; t++) {
      S5 *sl = (S5 *)(buf + off);
      for (guint i = 0; i < tl[t]; i++) {
        for (guint b = 0; b < OB; b++)
          for (guint k = 0; k < OM; k++)
            for (guint j = 0; j < SM5; j++) sl[i].band[b][k][j] = NAN;
        for (guint j = 0; j < G5; j++) sl[i].glob[j] = NAN;
      }
      S5 *one = &sl[(now / res[t]) % tl[t]];
      one->start = now - now % res[t];
      /* 40m RTTY (band 1, mode 1): 4 spots, active 2, paused a quarter */
      one->band[1][1][SKIM_SM_SPOTS] = 4;
      one->n[(1 * OM + 1) * SM5 + SKIM_SM_SPOTS] = 1;
      one->band[1][1][SKIM_SM_ACTIVE] = 2;
      one->n[(1 * OM + 1) * SM5 + SKIM_SM_ACTIVE] = 1;
      one->band[1][1][SKIM_SM_THERMAL] = 0.25f;
      one->n[(1 * OM + 1) * SM5 + SKIM_SM_THERMAL] = 1;
      one->glob[SKIM_SG_CPU_TEMP] = 66;
      one->n[OB * OM * SM5 + SKIM_SG_CPU_TEMP] = 1;
      off += tl[t] * sizeof(S5);
    }
    g_file_set_contents(path, buf, (gssize)len, NULL);
    g_free(buf);
    const char *bands[] = { "20m", "40m" };
    SkimStats *s = skim_stats_open(path, bands, 2);
    char *j = skim_stats_json(s, now, 1, 60);
    char *rs = series_of(strstr(j, "\"rtty\":"), "spots", "40m");
    char *rt = series_of(strstr(j, "\"rtty\":"), "thermal", "40m");
    check("40m RTTY's spots and its pause carried over in their own mode (not FT8's)",
          rs && strcmp(rs, "4") == 0 && rt && strcmp(rt, "0.25") == 0);
    check("… the CPU temperature too; FT8 and the helpers' CPU empty",
          strstr(j, "\"cpu_temp\":[66]") && strstr(j, "\"ft8\":null") && strstr(j, "\"cpu_helpers\":[null]"));
    g_free(rs); g_free(rt); g_free(j);
    /* FT8 from now on: 40m, two minutes */
    for (int i = 0; i < 2; i++) {
      SkimStatsMinute m = minute_of(0, 0, 0, NAN);
      m.band[1][SKIM_STATS_FT8][SKIM_SM_SPOTS] = 10;
      m.band[1][SKIM_STATS_FT8][SKIM_SM_STATIONS] = 6;
      m.band[1][SKIM_STATS_FT8][SKIM_SM_ACTIVE] = i ? 30 : 20;
      m.band[1][SKIM_STATS_FT8][SKIM_SM_SNR] = -12;
      m.glob[SKIM_SG_CPU_HELPERS] = 12;
      skim_stats_put(s, now + 1 + i, &m);
    }
    skim_stats_free(s);                          /* written as this version  */
    s = skim_stats_open(path, bands, 2);
    j = skim_stats_json(s, now + 2, 1, 60);
    const char *f8 = strstr(j, "\"ft8\":{");
    char *fs = series_of(f8, "spots", "40m"), *fa = series_of(f8, "active", "40m"),
         *fn = series_of(f8, "snr", "40m"), *f20 = series_of(f8, "spots", "20m");
    check("saved as this version and reopened: FT8's spots summed (20), active averaged (25), SNR -12",
          fs && strcmp(fs, "20") == 0 && fa && strcmp(fa, "25") == 0 && fn && strcmp(fn, "-12") == 0);
    check("… 20m had no FT8 (null); the helpers' CPU 12", f20 && strcmp(f20, "null") == 0 &&
          strstr(j, "\"cpu_helpers\":[12]"));
    rs = series_of(strstr(j, "\"rtty\":"), "spots", "40m");
    check("… the old RTTY minute still there", rs && strcmp(rs, "4") == 0);
    g_free(fs); g_free(fa); g_free(fn); g_free(f20); g_free(rs); g_free(j);
    skim_stats_free(s);
    char *keep = g_strconcat(path, ".v5", NULL);
    GStatBuf kb;
    check("… the version 5 file kept beside it, as it was (for an older build)",
          g_stat(keep, &kb) == 0 && (gsize)kb.st_size == len);
    g_remove(keep);
    g_free(keep);
    g_remove(path);
  }

  printf("== a version 6 file (CW, RTTY and FT8, no JS8)\n");
  {
    typedef struct {
      char    magic[8];
      guint32 version, minutes, bands, modes, sm_n, sg_n;
      char    names[OB][16];
      guint32 ntier, tier_res[3], tier_len[3], pad;
    } H6;
    enum { M6 = 3, N6 = OB * M6 * SM7 + G7 };
    typedef struct {
      gint64 start;
      float  band[OB][M6][SM7];
      float  glob[G7];
      guint8 n[N6];
    } S6;
    const guint res[3] = { 1, 15, 60 }, tl[3] = { SKIM_STATS_MINUTES, 90 * 24 * 4, 2 * 365 * 24 };
    gsize len = sizeof(H6);
    for (int t = 0; t < 3; t++) { len += tl[t] * sizeof(S6); }
    char *buf = g_malloc0(len);
    H6 *h = (H6 *)buf;
    memcpy(h->magic, "SKIMSTAT", 8);
    h->version = 6;
    h->bands = OB;
    h->modes = M6;
    h->sm_n = SM7;
    h->sg_n = G7;
    h->ntier = 3;
    for (int t = 0; t < 3; t++) { h->tier_res[t] = res[t]; h->tier_len[t] = tl[t]; }
    g_strlcpy(h->names[0], "20m", 16);
    g_strlcpy(h->names[1], "40m", 16);
    gsize off = sizeof(H6);
    for (int t = 0; t < 3; t++) {
      S6 *sl = (S6 *)(buf + off);
      for (guint i = 0; i < tl[t]; i++) {
        for (guint b = 0; b < OB; b++)
          for (guint k = 0; k < M6; k++)
            for (guint j = 0; j < SM7; j++) sl[i].band[b][k][j] = NAN;
        for (guint j = 0; j < G7; j++) sl[i].glob[j] = NAN;
      }
      S6 *one = &sl[(now / res[t]) % tl[t]];
      one->start = now - now % res[t];
      /* 20m FT8 (band 0, mode 2): 7 spots; 40m RTTY (band 1, mode 1): 3 */
      one->band[0][2][SKIM_SM_SPOTS] = 7;
      one->n[(0 * M6 + 2) * SM7 + SKIM_SM_SPOTS] = 1;
      one->band[0][2][SKIM_SM_ACTIVE] = 11;
      one->n[(0 * M6 + 2) * SM7 + SKIM_SM_ACTIVE] = 1;
      one->band[1][1][SKIM_SM_SPOTS] = 3;
      one->n[(1 * M6 + 1) * SM7 + SKIM_SM_SPOTS] = 1;
      one->band[1][1][SKIM_SM_ACTIVE] = 1;
      one->n[(1 * M6 + 1) * SM7 + SKIM_SM_ACTIVE] = 1;
      one->glob[SKIM_SG_CPU_HELPERS] = 9;
      one->n[OB * M6 * SM7 + SKIM_SG_CPU_HELPERS] = 1;
      off += tl[t] * sizeof(S6);
    }
    g_file_set_contents(path, buf, (gssize)len, NULL);
    g_free(buf);
    const char *bands[] = { "20m", "40m" };
    SkimStats *s = skim_stats_open(path, bands, 2);
    char *j = skim_stats_json(s, now, 1, 60);
    char *fs = series_of(strstr(j, "\"ft8\":"), "spots", "20m");
    char *rs = series_of(strstr(j, "\"rtty\":"), "spots", "40m");
    check("20m FT8's spots and 40m RTTY's carried over in their own modes",
          fs && strcmp(fs, "7") == 0 && rs && strcmp(rs, "3") == 0);
    check("… the helpers' CPU too; JS8 empty", strstr(j, "\"cpu_helpers\":[9]") && strstr(j, "\"js8\":null"));
    g_free(fs); g_free(rs); g_free(j);
    for (int i = 0; i < 2; i++) {                 /* JS8 from now on: 40m */
      SkimStatsMinute m = minute_of(0, 0, 0, NAN);
      m.band[1][SKIM_STATS_JS8][SKIM_SM_SPOTS] = 2;
      m.band[1][SKIM_STATS_JS8][SKIM_SM_STATIONS] = 1;
      m.band[1][SKIM_STATS_JS8][SKIM_SM_ACTIVE] = i ? 5 : 3;
      m.band[1][SKIM_STATS_JS8][SKIM_SM_SNR] = -20;
      skim_stats_put(s, now + 1 + i, &m);
    }
    skim_stats_free(s);                          /* written as this version  */
    s = skim_stats_open(path, bands, 2);
    j = skim_stats_json(s, now + 2, 1, 60);
    const char *j8 = strstr(j, "\"js8\":{");
    char *js = series_of(j8, "spots", "40m"), *ja = series_of(j8, "active", "40m"),
         *jn = series_of(j8, "snr", "40m"), *j20 = series_of(j8, "spots", "20m");
    check("saved as this version and reopened: JS8's spots summed (4), active averaged (4), SNR -20",
          js && strcmp(js, "4") == 0 && ja && strcmp(ja, "4") == 0 && jn && strcmp(jn, "-20") == 0);
    check("… 20m had no JS8 (null)", j20 && strcmp(j20, "null") == 0);
    fs = series_of(strstr(j, "\"ft8\":"), "spots", "20m");
    check("… the old FT8 minute still there", fs && strcmp(fs, "7") == 0);
    g_free(js); g_free(ja); g_free(jn); g_free(j20); g_free(fs); g_free(j);
    skim_stats_free(s);
    char *keep = g_strconcat(path, ".v6", NULL);
    GStatBuf kb;
    check("… the version 6 file kept beside it, as it was (for an older build)",
          g_stat(keep, &kb) == 0 && (gsize)kb.st_size == len);
    g_remove(keep);
    g_free(keep);
    g_remove(path);
  }

  printf("== a version 7 file (8 bands, no Red Pitaya series)\n");
  {
    typedef struct {
      char    magic[8];
      guint32 version, minutes, bands, modes, sm_n, sg_n;
      char    names[OB][16];
      guint32 ntier, tier_res[3], tier_len[3], pad;
    } H7;
    enum { M6 = 4, N6 = OB * M6 * SM7 + G7 };
    typedef struct {
      gint64 start;
      float  band[OB][M6][SM7];
      float  glob[G7];
      guint8 n[N6];
    } S7;
    const guint res[3] = { 1, 15, 60 }, tl[3] = { SKIM_STATS_MINUTES, 90 * 24 * 4, 2 * 365 * 24 };
    gsize len = sizeof(H7);
    for (int t = 0; t < 3; t++) { len += tl[t] * sizeof(S7); }
    char *buf = g_malloc0(len);
    H7 *h = (H7 *)buf;
    memcpy(h->magic, "SKIMSTAT", 8);
    h->version = 7;
    h->bands = OB;
    h->modes = M6;
    h->sm_n = SM7;
    h->sg_n = G7;
    h->ntier = 3;
    for (int t = 0; t < 3; t++) { h->tier_res[t] = res[t]; h->tier_len[t] = tl[t]; }
    g_strlcpy(h->names[0], "20m", 16);
    g_strlcpy(h->names[1], "40m", 16);
    gsize off = sizeof(H7);
    for (int t = 0; t < 3; t++) {
      S7 *sl = (S7 *)(buf + off);
      for (guint i = 0; i < tl[t]; i++) {
        for (guint b = 0; b < OB; b++)
          for (guint k = 0; k < M6; k++)
            for (guint j = 0; j < SM7; j++) sl[i].band[b][k][j] = NAN;
        for (guint j = 0; j < G7; j++) sl[i].glob[j] = NAN;
      }
      S7 *one = &sl[(now / res[t]) % tl[t]];
      one->start = now - now % res[t];
      /* 20m FT8 (band 0, mode 2): 7 spots; 40m RTTY (band 1, mode 1): 3 */
      one->band[0][2][SKIM_SM_SPOTS] = 7;
      one->n[(0 * M6 + 2) * SM7 + SKIM_SM_SPOTS] = 1;
      one->band[0][2][SKIM_SM_ACTIVE] = 11;
      one->n[(0 * M6 + 2) * SM7 + SKIM_SM_ACTIVE] = 1;
      one->band[1][1][SKIM_SM_SPOTS] = 3;
      one->n[(1 * M6 + 1) * SM7 + SKIM_SM_SPOTS] = 1;
      one->band[1][1][SKIM_SM_ACTIVE] = 1;
      one->n[(1 * M6 + 1) * SM7 + SKIM_SM_ACTIVE] = 1;
      one->glob[SKIM_SG_CPU_HELPERS] = 9;
      one->n[OB * M6 * SM7 + SKIM_SG_CPU_HELPERS] = 1;
      off += tl[t] * sizeof(S7);
    }
    g_file_set_contents(path, buf, (gssize)len, NULL);
    g_free(buf);
    const char *bands[] = { "20m", "40m" };
    SkimStats *s = skim_stats_open(path, bands, 2);
    char *j = skim_stats_json(s, now, 1, 60);
    char *fs = series_of(strstr(j, "\"ft8\":"), "spots", "20m");
    char *rs = series_of(strstr(j, "\"rtty\":"), "spots", "40m");
    check("20m FT8's spots and 40m RTTY's carried over in their own modes",
          fs && strcmp(fs, "7") == 0 && rs && strcmp(rs, "3") == 0);
    check("… the helpers' CPU too; the Red Pitaya's series empty",
          strstr(j, "\"cpu_helpers\":[9]") && strstr(j, "\"rp_temp\":[null]") &&
              strstr(j, "\"rp_mbps_b\":[null]"));
    g_free(fs); g_free(rs); g_free(j);
    for (int i = 0; i < 2; i++) {                 /* JS8 from now on: 40m */
      SkimStatsMinute m = minute_of(0, 0, 0, NAN);
      m.band[1][SKIM_STATS_JS8][SKIM_SM_SPOTS] = 2;
      m.band[1][SKIM_STATS_JS8][SKIM_SM_STATIONS] = 1;
      m.band[1][SKIM_STATS_JS8][SKIM_SM_ACTIVE] = i ? 5 : 3;
      m.band[1][SKIM_STATS_JS8][SKIM_SM_SNR] = -20;
      skim_stats_put(s, now + 1 + i, &m);
    }
    skim_stats_free(s);                          /* written as this version  */
    s = skim_stats_open(path, bands, 2);
    j = skim_stats_json(s, now + 2, 1, 60);
    const char *j8 = strstr(j, "\"js8\":{");
    char *js = series_of(j8, "spots", "40m"), *ja = series_of(j8, "active", "40m"),
         *jn = series_of(j8, "snr", "40m"), *j20 = series_of(j8, "spots", "20m");
    check("saved as this version and reopened: JS8's spots summed (4), active averaged (4), SNR -20",
          js && strcmp(js, "4") == 0 && ja && strcmp(ja, "4") == 0 && jn && strcmp(jn, "-20") == 0);
    check("… 20m had no JS8 (null)", j20 && strcmp(j20, "null") == 0);
    fs = series_of(strstr(j, "\"ft8\":"), "spots", "20m");
    check("… the old FT8 minute still there", fs && strcmp(fs, "7") == 0);
    g_free(js); g_free(ja); g_free(jn); g_free(j20); g_free(fs); g_free(j);
    skim_stats_free(s);
    char *keep = g_strconcat(path, ".v7", NULL);
    GStatBuf kb;
    check("… the version 7 file kept beside it, as it was (for an older build)",
          g_stat(keep, &kb) == 0 && (gsize)kb.st_size == len);
    g_remove(keep);
    g_free(keep);
    g_remove(path);
  }

  printf("== a version 8 file (16 bands, no Red Pitaya overflows, peaks or clips)\n");
  {
    enum { G8 = 13, NB8 = SKIM_STATS_BANDS, M8 = SKIM_STATS_MODES, N8 = NB8 * M8 * SM7 + G8 };
    typedef struct {
      char    magic[8];
      guint32 version, minutes, bands, modes, sm_n, sg_n;
      char    names[NB8][16];
      guint32 ntier, tier_res[3], tier_len[3], pad;
    } H8;
    typedef struct {
      gint64 start;
      float  band[NB8][M8][SM7];
      float  glob[G8];
      guint8 n[N8];
    } S8;
    const guint res[3] = { 1, 15, 60 }, tl[3] = { SKIM_STATS_MINUTES, 90 * 24 * 4, 2 * 365 * 24 };
    gsize len = sizeof(H8);
    for (int t = 0; t < 3; t++) { len += tl[t] * sizeof(S8); }
    char *buf = g_malloc0(len);
    H8 *h = (H8 *)buf;
    memcpy(h->magic, "SKIMSTAT", 8);
    h->version = 8;
    h->bands = NB8;
    h->modes = M8;
    h->sm_n = SM7;
    h->sg_n = G8;
    h->ntier = 3;
    for (int t = 0; t < 3; t++) { h->tier_res[t] = res[t]; h->tier_len[t] = tl[t]; }
    g_strlcpy(h->names[0], "20m", 16);
    g_strlcpy(h->names[1], "40m", 16);
    gsize off = sizeof(H8);
    for (int t = 0; t < 3; t++) {
      S8 *sl = (S8 *)(buf + off);
      for (guint i = 0; i < tl[t]; i++) {
        for (guint b = 0; b < NB8; b++)
          for (guint k = 0; k < M8; k++)
            for (guint j = 0; j < SM7; j++) sl[i].band[b][k][j] = NAN;
        for (guint j = 0; j < G8; j++) sl[i].glob[j] = NAN;
      }
      S8 *one = &sl[(now / res[t]) % tl[t]];
      one->start = now - now % res[t];
      /* 40m CW (band 1, mode 0): 5 spots; the board's FPGA at 61 °C */
      one->band[1][0][SKIM_SM_SPOTS] = 5;
      one->n[(1 * M8 + 0) * SM7 + SKIM_SM_SPOTS] = 1;
      one->glob[SKIM_SG_RP_TEMP] = 61;
      one->n[NB8 * M8 * SM7 + SKIM_SG_RP_TEMP] = 1;
      off += tl[t] * sizeof(S8);
    }
    g_file_set_contents(path, buf, (gssize)len, NULL);
    g_free(buf);
    const char *bands[] = { "20m", "40m" };
    SkimStats *s = skim_stats_open(path, bands, 2);
    char *j = skim_stats_json(s, now, 1, 60);
    char *cs = series_of(strstr(j, "\"cw\":"), "spots", "40m");
    check("40m CW's spots and the FPGA's temperature carried over",
          cs && strcmp(cs, "5") == 0 && strstr(j, "\"rp_temp\":[61]"));
    check("… the overflows, peaks and clips empty",
          strstr(j, "\"rp_ovf\":[null]") && strstr(j, "\"rp_peak1\":[null]") && strstr(j, "\"rp_clip2\":[null]"));
    g_free(cs); g_free(j);
    for (int i = 0; i < 2; i++) {                 /* from now on: the new series */
      SkimStatsMinute m = minute_of(0, 0, 0, NAN);
      m.glob[SKIM_SG_RP_OVF] = 3;
      m.glob[SKIM_SG_RP_PEAK1] = i ? -12.5f : -20;
      m.glob[SKIM_SG_RP_CLIP1] = 2;
      skim_stats_put(s, now + 1 + i, &m);
    }
    skim_stats_free(s);                          /* written as this version  */
    s = skim_stats_open(path, bands, 2);
    j = skim_stats_json(s, now + 2, 1, 60);
    check("saved as this version and reopened: overflows summed (6), the loudest peak (-12.5), clips summed (4)",
          strstr(j, "\"rp_ovf\":[6]") && strstr(j, "\"rp_peak1\":[-12.5]") && strstr(j, "\"rp_clip1\":[4]"));
    check("… the old FPGA minute still there", strstr(j, "\"rp_temp\":[61]") != NULL);
    g_free(j);
    skim_stats_free(s);
    char *keep = g_strconcat(path, ".v8", NULL);
    GStatBuf kb;
    check("… the version 8 file kept beside it, as it was (for an older build)",
          g_stat(keep, &kb) == 0 && (gsize)kb.st_size == len);
    g_remove(keep);
    g_free(keep);
    g_remove(path);
  }

  printf("== a version 9 file (no losses)\n");
  {
    enum { G9 = 18, NB9 = SKIM_STATS_BANDS, M9 = SKIM_STATS_MODES, N9 = NB9 * M9 * SM7 + G9 };
    typedef struct {
      char    magic[8];
      guint32 version, minutes, bands, modes, sm_n, sg_n;
      char    names[NB9][16];
      guint32 ntier, tier_res[3], tier_len[3], pad;
    } H9;
    typedef struct {
      gint64 start;
      float  band[NB9][M9][SM7];
      float  glob[G9];
      guint8 n[N9];
    } S9;
    const guint res[3] = { 1, 15, 60 }, tl[3] = { SKIM_STATS_MINUTES, 90 * 24 * 4, 2 * 365 * 24 };
    gsize len = sizeof(H9);
    for (int t = 0; t < 3; t++) { len += tl[t] * sizeof(S9); }
    char *buf = g_malloc0(len);
    H9 *h = (H9 *)buf;
    memcpy(h->magic, "SKIMSTAT", 8);
    h->version = 9;
    h->bands = NB9;
    h->modes = M9;
    h->sm_n = SM7;
    h->sg_n = G9;
    h->ntier = 3;
    for (int t = 0; t < 3; t++) { h->tier_res[t] = res[t]; h->tier_len[t] = tl[t]; }
    g_strlcpy(h->names[0], "20m", 16);
    g_strlcpy(h->names[1], "40m", 16);
    gsize off = sizeof(H9);
    for (int t = 0; t < 3; t++) {
      S9 *sl = (S9 *)(buf + off);
      for (guint i = 0; i < tl[t]; i++) {
        for (guint b = 0; b < NB9; b++)
          for (guint k = 0; k < M9; k++)
            for (guint j = 0; j < SM7; j++) sl[i].band[b][k][j] = NAN;
        for (guint j = 0; j < G9; j++) sl[i].glob[j] = NAN;
      }
      S9 *one = &sl[(now / res[t]) % tl[t]];
      one->start = now - now % res[t];
      /* 20m FT8 (band 0, mode 2): 7 spots; IN2 clipped twice (the last version 9 series) */
      one->band[0][SKIM_STATS_FT8][SKIM_SM_SPOTS] = 7;
      one->n[(0 * M9 + SKIM_STATS_FT8) * SM7 + SKIM_SM_SPOTS] = 1;
      one->band[0][SKIM_STATS_FT8][SKIM_SM_ACTIVE] = 3;   /* a mode is in the answer once it ran */
      one->n[(0 * M9 + SKIM_STATS_FT8) * SM7 + SKIM_SM_ACTIVE] = 1;
      one->glob[SKIM_SG_RP_CLIP2] = 2;
      one->n[NB9 * M9 * SM7 + SKIM_SG_RP_CLIP2] = 1;
      off += tl[t] * sizeof(S9);
    }
    g_file_set_contents(path, buf, (gssize)len, NULL);
    g_free(buf);
    const char *bands[] = { "20m", "40m" };
    SkimStats *s = skim_stats_open(path, bands, 2);
    char *j = skim_stats_json(s, now, 1, 60);
    char *fs = series_of(strstr(j, "\"ft8\":"), "spots", "20m");
    check("20m FT8's spots and IN2's clips carried over",
          fs && strcmp(fs, "7") == 0 && strstr(j, "\"rp_clip2\":[2]"));
    check("… the losses empty", strstr(j, "\"digi_drop\":[null]") && strstr(j, "\"pipe_drop\":[null]") &&
                                    strstr(j, "\"ft8_skip\":[null]") && strstr(j, "\"js8_skip\":[null]") &&
                                    strstr(j, "\"v4_late\":[null]"));
    g_free(fs); g_free(j);
    for (int i = 0; i < 2; i++) {                 /* from now on: the losses */
      SkimStatsMinute m = minute_of(0, 0, 0, NAN);
      m.glob[SKIM_SG_DIGI_DROP] = i ? 0.5f : 2;
      m.glob[SKIM_SG_PIPE_DROP] = 3;
      m.glob[SKIM_SG_FT8_SKIP] = 1;
      m.glob[SKIM_SG_JS8_SKIP] = i;
      m.glob[SKIM_SG_V4_LATE] = i ? 10 : 4;
      skim_stats_put(s, now + 1 + i, &m);
    }
    skim_stats_free(s);                          /* written as this version  */
    s = skim_stats_open(path, bands, 2);
    j = skim_stats_json(s, now + 2, 1, 60);
    check("saved as this version and reopened: the worst front-end drop (2), pipeline drops and "
          "FT8/JS8 skips summed (6, 2, 1), CW v4's worst late share (10)",
          strstr(j, "\"digi_drop\":[2]") && strstr(j, "\"pipe_drop\":[6]") && strstr(j, "\"ft8_skip\":[2]") &&
          strstr(j, "\"js8_skip\":[1]") && strstr(j, "\"v4_late\":[10]"));
    check("… the old clips still there", strstr(j, "\"rp_clip2\":[2]") != NULL);
    g_free(j);
    skim_stats_free(s);
    char *keep = g_strconcat(path, ".v9", NULL);
    GStatBuf kb;
    check("… the version 9 file kept beside it, as it was (for an older build)",
          g_stat(keep, &kb) == 0 && (gsize)kb.st_size == len);
    g_remove(keep);
    g_free(keep);
    g_remove(path);
  }

  printf("== a version 10 file (no CW v4 guard's pauses)\n");
  {
    enum { G10 = 23, NB = SKIM_STATS_BANDS, M = SKIM_STATS_MODES, N10 = NB * M * SM7 + G10 };
    typedef struct {
      char    magic[8];
      guint32 version, minutes, bands, modes, sm_n, sg_n;
      char    names[NB][16];
      guint32 ntier, tier_res[3], tier_len[3], pad;
    } H10;
    typedef struct {
      gint64 start;
      float  band[NB][M][SM7];
      float  glob[G10];
      guint8 n[N10];
    } S10;
    const guint res[3] = { 1, 15, 60 }, tl[3] = { SKIM_STATS_MINUTES, 90 * 24 * 4, 2 * 365 * 24 };
    gsize len = sizeof(H10);
    for (int t = 0; t < 3; t++) { len += tl[t] * sizeof(S10); }
    char *buf = g_malloc0(len);
    H10 *h = (H10 *)buf;
    memcpy(h->magic, "SKIMSTAT", 8);
    h->version = 10;
    h->bands = NB;
    h->modes = M;
    h->sm_n = SM7;
    h->sg_n = G10;
    h->ntier = 3;
    for (int t = 0; t < 3; t++) { h->tier_res[t] = res[t]; h->tier_len[t] = tl[t]; }
    g_strlcpy(h->names[0], "20m", 16);
    g_strlcpy(h->names[1], "40m", 16);
    gsize off = sizeof(H10);
    for (int t = 0; t < 3; t++) {
      S10 *sl = (S10 *)(buf + off);
      for (guint i = 0; i < tl[t]; i++) {
        for (guint b = 0; b < NB; b++)
          for (guint k = 0; k < M; k++)
            for (guint j = 0; j < SM7; j++) sl[i].band[b][k][j] = NAN;
        for (guint j = 0; j < G10; j++) sl[i].glob[j] = NAN;
      }
      S10 *one = &sl[(now / res[t]) % tl[t]];
      one->start = now - now % res[t];
      /* 40m CW (band 1, mode 0): 5 spots, a quarter of it thermal; v4 late 12 % */
      one->band[1][0][SKIM_SM_SPOTS] = 5;
      one->n[(1 * M + 0) * SM7 + SKIM_SM_SPOTS] = 1;
      one->band[1][0][SKIM_SM_THERMAL] = 0.25f;
      one->n[(1 * M + 0) * SM7 + SKIM_SM_THERMAL] = 1;
      one->glob[SKIM_SG_V4_LATE] = 12;
      one->n[NB * M * SM7 + SKIM_SG_V4_LATE] = 1;
      off += tl[t] * sizeof(S10);
    }
    g_file_set_contents(path, buf, (gssize)len, NULL);
    g_free(buf);
    const char *bands[] = { "20m", "40m" };
    SkimStats *s = skim_stats_open(path, bands, 2);
    char *j = skim_stats_json(s, now, 1, 60);
    char *sp = series_of(j, "spots", "40m"), *th = series_of(j, "thermal", "40m"),
         *ld = series_of(j, "load_shed", "40m");
    check("40m CW's spots, its thermal share and the v4 late share carried over",
          sp && strcmp(sp, "5") == 0 && th && strcmp(th, "0.25") == 0 && strstr(j, "\"v4_late\":[12]"));
    check("… the CW v4 guard's share empty", ld && strcmp(ld, "null") == 0);
    g_free(sp); g_free(th); g_free(ld); g_free(j);
    for (int i = 0; i < 2; i++) {                 /* from now on: the guard's share */
      SkimStatsMinute m = minute_of(0, 0, 0, NAN);
      m.band[1][0][SKIM_SM_LOAD] = i ? 1.0f : 0.0f;
      m.glob[SKIM_SG_V4_LATE] = i ? 0 : 6;
      skim_stats_put(s, now + 1 + i, &m);
    }
    skim_stats_free(s);                          /* written as this version  */
    s = skim_stats_open(path, bands, 2);
    j = skim_stats_json(s, now + 2, 1, 60);
    ld = series_of(j, "load_shed", "40m");
    check("saved as this version and reopened: the guard's share averaged (0.5)",
          ld && strcmp(ld, "0.5") == 0);
    check("… v4 late: the worst minute (12) and the mean of the minutes (6)",
          strstr(j, "\"v4_late\":[12]") && strstr(j, "\"v4_late_mean\":[6]"));
    g_free(ld); g_free(j);
    skim_stats_free(s);
    char *keep = g_strconcat(path, ".v10", NULL);
    GStatBuf kb;
    check("… the version 10 file kept beside it, as it was (for an older build)",
          g_stat(keep, &kb) == 0 && (gsize)kb.st_size == len);
    g_remove(keep);
    g_free(keep);
    g_remove(path);
  }

  printf("== a version 11 file (no totals behind the losses)\n");
  {
    enum { G11 = 24, NB = SKIM_STATS_BANDS, M = SKIM_STATS_MODES, SM = SKIM_SM_N, N11 = NB * M * SM + G11 };
    typedef struct {
      char    magic[8];
      guint32 version, minutes, bands, modes, sm_n, sg_n;
      char    names[NB][16];
      guint32 ntier, tier_res[3], tier_len[3], pad;
    } H11;
    typedef struct {
      gint64 start;
      float  band[NB][M][SM];
      float  glob[G11];
      guint8 n[N11];
    } S11;
    const guint res[3] = { 1, 15, 60 }, tl[3] = { SKIM_STATS_MINUTES, 90 * 24 * 4, 2 * 365 * 24 };
    gsize len = sizeof(H11);
    for (int t = 0; t < 3; t++) { len += tl[t] * sizeof(S11); }
    char *buf = g_malloc0(len);
    H11 *h = (H11 *)buf;
    memcpy(h->magic, "SKIMSTAT", 8);
    h->version = 11;
    h->bands = NB;
    h->modes = M;
    h->sm_n = SM;
    h->sg_n = G11;
    h->ntier = 3;
    for (int t = 0; t < 3; t++) { h->tier_res[t] = res[t]; h->tier_len[t] = tl[t]; }
    g_strlcpy(h->names[0], "20m", 16);
    g_strlcpy(h->names[1], "40m", 16);
    gsize off = sizeof(H11);
    for (int t = 0; t < 3; t++) {
      S11 *sl = (S11 *)(buf + off);
      for (guint i = 0; i < tl[t]; i++) {
        for (guint b = 0; b < NB; b++)
          for (guint k = 0; k < M; k++)
            for (guint j = 0; j < SM; j++) sl[i].band[b][k][j] = NAN;
        for (guint j = 0; j < G11; j++) sl[i].glob[j] = NAN;
      }
      S11 *one = &sl[(now / res[t]) % tl[t]];
      one->start = now - now % res[t];
      /* 40m CW (band 1, mode 0): 5 spots, the v4 guard's share; 3 FT8 cycles skipped, a restart of the board */
      one->band[1][0][SKIM_SM_SPOTS] = 5;
      one->n[(1 * M + 0) * SM + SKIM_SM_SPOTS] = 1;
      one->band[1][0][SKIM_SM_LOAD] = 0.5f;
      one->n[(1 * M + 0) * SM + SKIM_SM_LOAD] = 1;
      one->glob[SKIM_SG_FT8_SKIP] = 3;
      one->n[NB * M * SM + SKIM_SG_FT8_SKIP] = 1;
      one->glob[SKIM_SG_RP_BOOT] = 1;
      one->n[NB * M * SM + SKIM_SG_RP_BOOT] = 1;
      off += tl[t] * sizeof(S11);
    }
    g_file_set_contents(path, buf, (gssize)len, NULL);
    g_free(buf);
    const char *bands[] = { "20m", "40m" };
    SkimStats *s = skim_stats_open(path, bands, 2);
    char *j = skim_stats_json(s, now, 1, 60);
    char *sp = series_of(j, "spots", "40m"), *ld = series_of(j, "load_shed", "40m");
    check("40m CW's spots, the v4 guard's share, the FT8 skips and the board's restart carried over",
          sp && strcmp(sp, "5") == 0 && ld && strcmp(ld, "0.5") == 0 && strstr(j, "\"ft8_skip\":[3]") &&
          strstr(j, "\"rp_boot\":[1]"));
    check("… the totals behind the losses empty", strstr(j, "\"pipe_blocks\":[null]") &&
          strstr(j, "\"ft8_cycles\":[null]") && strstr(j, "\"js8_periods\":[null]") && strstr(j, "\"rp_pkts\":[null]"));
    g_free(sp); g_free(ld); g_free(j);
    for (int i = 0; i < 2; i++) {                 /* from now on: of how many */
      SkimStatsMinute m = minute_of(0, 0, 0, NAN);
      m.glob[SKIM_SG_PIPE_DROP] = i;
      m.glob[SKIM_SG_PIPE_BLOCKS] = 2500;
      m.glob[SKIM_SG_FT8_SKIP] = 1;
      m.glob[SKIM_SG_FT8_CYCLES] = 16;
      m.glob[SKIM_SG_JS8_PERIODS] = 22;
      m.glob[SKIM_SG_RP_PKTS] = 3000;
      skim_stats_put(s, now + 1 + i, &m);
    }
    skim_stats_free(s);                          /* written as this version  */
    s = skim_stats_open(path, bands, 2);
    j = skim_stats_json(s, now + 2, 1, 60);
    check("saved as this version and reopened: the totals summed (5000 blocks, 32 cycles, 44 periods, "
          "6000 packets) beside what was let go (1 block, 5 cycles)",
          strstr(j, "\"pipe_blocks\":[5000]") && strstr(j, "\"ft8_cycles\":[32]") &&
          strstr(j, "\"js8_periods\":[44]") && strstr(j, "\"rp_pkts\":[6000]") &&
          strstr(j, "\"pipe_drop\":[1]") && strstr(j, "\"ft8_skip\":[5]"));
    g_free(j);
    skim_stats_free(s);
    char *keep = g_strconcat(path, ".v11", NULL);
    GStatBuf kb;
    check("… the version 11 file kept beside it, as it was (for an older build)",
          g_stat(keep, &kb) == 0 && (gsize)kb.st_size == len);
    g_remove(keep);
    g_free(keep);
    g_remove(path);
  }

  printf("== the 15-minute and hour rings\n");
  {
    char *p2 = g_build_filename(dir, "tiers.bin", NULL);
    const char *bands[] = { "20m" };
    SkimStats *s = skim_stats_open(p2, bands, 1);
    const gint64 hb = now - now % 60;            /* the current hour            */
    const gint64 t0 = hb - 180;                  /* the three before: a spot a minute */
    for (gint64 m = t0; m < hb; m++) {
      SkimStatsMinute r = minute_of(1, 0, (m - t0) < 90 ? 10 : 20, NAN);
      r.glob[SKIM_SG_LOST] = m == t0 + 100 ? 7.5f : 0;
      skim_stats_put(s, m, &r);
    }
    char *j = skim_stats_json(s, now, 720, 0);  /* 30 days: past the minutes  */
    check("30 days: the 15-minute ring, hour buckets (step 60, 720 of them)",
          strstr(j, "\"step_min\":60,\"n\":720,\"res_min\":15") != NULL);
    char *sp = series_of(j, "spots", "20m");
    check("… counts summed across the ring's slots (… 60,60,60,null)",
          sp && g_str_has_suffix(sp, ",60,60,60,null"));
    char *ac = series_of(j, "active", "20m");
    check("… levels averaged by the minutes they hold (10, then 10/20 halves, 20)",
          ac && g_str_has_suffix(ac, ",10,15,20,null"));
    g_free(sp); g_free(ac);
    check("… the worst lost minute kept", strstr(j, ",7.5,") != NULL);
    g_free(j);
    j = skim_stats_json(s, now, 24 * 365, 0);   /* a year: the hour ring      */
    check("a year: the hour ring (res 60), whole hours per bucket",
          strstr(j, "\"res_min\":60") && strstr(j, "\"step_min\":780,"));
    sp = series_of(j, "spots", "20m");
    check("… the three hours' 180 spots in it", sp && strstr(sp, "180"));
    g_free(sp); g_free(j);
    j = skim_stats_json(s, now, 24 * 900, 0);
    check("asked for more than two years: two years", strstr(j, "\"res_min\":60") != NULL);
    g_free(j);
    j = skim_stats_json(s, hb - 120, 1, 60);    /* a window in the past       */
    check("a window ending two hours ago: that hour's 60 spots, its t0",
          strstr(j, "\"spots\":{\"20m\":[60]}") != NULL);
    g_free(j);
    j = skim_stats_json(s, now, 3, 1);
    skim_stats_free(s);
    s = skim_stats_open(p2, bands, 1);
    char *j2 = skim_stats_json(s, now, 3, 1);
    char *j3 = skim_stats_json(s, now, 720, 0);
    check("reopened: the same minutes, and the rings kept",
          strcmp(j, j2) == 0 && strstr(j3, ",60,60,60,null"));
    g_free(j); g_free(j2); g_free(j3);
    skim_stats_free(s);
    g_remove(p2);
    g_free(p2);
  }

  printf("== a foreign file\n");
  {
    g_file_set_contents(path, "not a history", -1, NULL);
    const char *bands[] = { "20m" };
    SkimStats *s = skim_stats_open(path, bands, 1);
    char *j = skim_stats_json(s, now, 1, 60);
    check("starts a fresh ring (one bucket, null)", strstr(j, "\"spots\":{\"20m\":[null]}") != NULL);
    g_free(j);
    skim_stats_free(s);
  }

  g_remove(path);
  char *sub = g_path_get_dirname(path);
  g_rmdir(sub);
  g_rmdir(dir);
  g_free(sub); g_free(path); g_free(dir);
  printf("\n%s (%d of %d checks failed)\n", fails ? "FAIL" : "PASS", fails, checks);
  return fails ? 1 : 0;
}
