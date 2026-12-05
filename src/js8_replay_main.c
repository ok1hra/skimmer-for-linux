/* ionospotter-js8-replay — a recorded IQ file (cf32 + .meta, as ionospotter-hpsdr-probe
 * and [record] write it) through the whole [js8] (src/headless/js8.c): the
 * DSP, every submode's periods on the recording's own clock, ionospotter-js8d.
 * Prints every frame, the spots it would send (FEED = confirmed, PAGE = a
 * deep call not confirmed yet), and the decoder's CPU time — the bench on
 * real air, and with --keep DIR the periods' WAVs to run JS8Call on. Faster
 * than real time, yet every period is decoded (no skips).
 *
 *   ionospotter-js8-replay FILE.cf32 [--threads N] [--submodes LIST] [--oneshot]
 *                      [--clean Q] [--keep DIR] [--decoder PATH] [--start UNIX]
 *                      [--b B.cf32 [--phase MODE] [--digital combined|merged]]
 *
 * --oneshot runs the helper once a period (no state between periods)
 * instead of one kept running a dial; --clean is the quality from which a
 * frame counts as clean (default 0.80, as [js8] clean).
 *
 * The start is the .meta's start_unix (else its "start:" to the second);
 * --start overrides it.
 *
 * --b: a band on both antennas, as the product runs it (docs/PHASING.md,
 * "The digital modes"; as ionospotter-ft8-replay --b): FILE is antenna A,
 * B.cf32 antenna B of the same samples ([record] of a phased band). A phased
 * CW pipeline (CW v4, --phase auto|mvdr|mrc|a|b, default auto) gives the
 * band-level coefficients of the digital modes, refreshed each stream
 * second, and the combination is what JS8 decodes — with --digital merged
 * ([phase] digital) both antennas are decoded beside it, a frame once: each
 * DEC line says who decoded it ("src"), each CYC line what the three found
 * in a period that held a frame.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include <glib/gstdio.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

#include "engine/band_combine.h"
#include "engine/pipeline.h"
#include "headless/js8.h"

static guint nspots;
static GMutex lock;

static void cycle_cb(const SkimHdJs8Cycle *c, gpointer user) {
  (void)user;
  guint all = 0;
  for (guint k = 1; k < 8; k++) { all += c->n[k]; }
  if (!all) { return; }
  char a[G_ASCII_DTOSTR_BUF_SIZE] = "null";
  if (!isnan(c->snr_ba_db)) { g_ascii_formatd(a, sizeof a, "%.1f", c->snr_ba_db); }
  g_mutex_lock(&lock);
  printf("CYC {\"t\":%" G_GINT64_FORMAT ",\"sub\":\"%s\",\"dial\":%.0f,\"n\":[%u,%u,%u,%u,%u,%u,%u,%u],"
         "\"snr_ba_db\":%s,\"snr_n\":%u}\n",
         c->start_ms, c->sub, c->dial_hz, c->n[0], c->n[1], c->n[2], c->n[3], c->n[4], c->n[5], c->n[6],
         c->n[7], a, c->snr_n);
  g_mutex_unlock(&lock);
}

static void spot_cb(const char *call, double freq_hz, int snr, gboolean cq, const char *band,
                    const char *grid, gint64 t, gboolean confirmed, const char *msg, gpointer user) {
  (void)user; (void)t; (void)msg;
  g_mutex_lock(&lock);
  printf("SPOT %-12s JS8 %9.1f kHz %4d dB %s %s %s %s\n", call, freq_hz / 1e3, snr, cq ? "CQ" : "DE",
         band, grid && *grid ? grid : "-", confirmed ? "FEED" : "PAGE");
  nspots++;
  g_mutex_unlock(&lock);
}

static gboolean meta(const char *path, double *centre, double *rate, double *start) {
  char *m = g_strconcat(path, ".meta", NULL), *text = NULL;
  const gboolean ok = g_file_get_contents(m, &text, NULL, NULL);
  g_free(m);
  if (!ok) { return FALSE; }
  char **lines = g_strsplit(text, "\n", -1);
  double su = 0;
  for (char **l = lines; *l; l++) {
    if (g_str_has_prefix(*l, "center_hz:")) { *centre = g_ascii_strtod(*l + 10, NULL); }
    if (g_str_has_prefix(*l, "rate_hz:")) { *rate = g_ascii_strtod(*l + 8, NULL); }
    if (g_str_has_prefix(*l, "start_unix:")) { su = g_ascii_strtod(*l + 11, NULL); }
    int Y, M, D, h, mi, s;
    if (g_str_has_prefix(*l, "start:") &&
        sscanf(*l + 6, " %d-%d-%d %d:%d:%d", &Y, &M, &D, &h, &mi, &s) == 6) {
      int off = 0;
      const char *plus = strrchr(*l, '+'), *minus = strrchr(*l + 10, '-');
      const char *z = plus ? plus : minus;
      if (z && strlen(z) >= 5) {
        const int v = atoi(z + 1);
        off = (v / 100 * 3600 + v % 100 * 60) * (*z == '-' ? -1 : 1);
      }
      GDateTime *dt = g_date_time_new_utc(Y, M, D, h, mi, s);
      if (dt) {
        *start = (double)g_date_time_to_unix(dt) - off;
        g_date_time_unref(dt);
      }
    }
  }
  if (su > 0) { *start = su; }
  g_strfreev(lines);
  g_free(text);
  return *centre > 0 && *rate > 0 && *start > 0;
}

int main(int argc, char **argv) {
  const char *file = NULL, *keep = NULL, *decoder = NULL, *subs = "normal,fast,turbo,slow";
  const char *file_b = NULL, *digital = "combined";
  guint threads = 2;
  gboolean serve = TRUE, merged = FALSE, usage = FALSE;
  double start = 0, start_arg = 0, clean = 0.80;
  SkimCombinerConfig pcfg;
  skim_combiner_config_default(&pcfg);
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--threads") && i + 1 < argc) { threads = (guint)atoi(argv[++i]); }
    else if (!strcmp(argv[i], "--submodes") && i + 1 < argc) { subs = argv[++i]; }
    else if (!strcmp(argv[i], "--clean") && i + 1 < argc) { clean = g_ascii_strtod(argv[++i], NULL); }
    else if (!strcmp(argv[i], "--keep") && i + 1 < argc) { keep = argv[++i]; }
    else if (!strcmp(argv[i], "--decoder") && i + 1 < argc) { decoder = argv[++i]; }
    else if (!strcmp(argv[i], "--start") && i + 1 < argc) { start_arg = g_ascii_strtod(argv[++i], NULL); }
    else if (!strcmp(argv[i], "--oneshot")) { serve = FALSE; }
    else if (!strcmp(argv[i], "--b") && i + 1 < argc) { file_b = argv[++i]; }
    else if (!strcmp(argv[i], "--phase") && i + 1 < argc) { usage |= !skim_phase_mode_parse(argv[++i], &pcfg.mode); }
    else if (!strcmp(argv[i], "--digital") && i + 1 < argc) {
      digital = argv[++i];
      merged = !strcmp(digital, "merged");
      usage |= !merged && strcmp(digital, "combined") != 0;
    }
    else if (!file) { file = argv[i]; }
  }
  double centre = 0, rate = 0;
  guint bits = 0;
  if (usage || !file || !meta(file, &centre, &rate, &start) || !skim_js8_parse_submodes(subs, &bits)) {
    fprintf(stderr, "usage: %s FILE.cf32 [--threads N] [--submodes LIST] [--oneshot] [--clean Q] "
                    "[--keep DIR] [--decoder PATH] [--start UNIX] [--b B.cf32 [--phase auto|mvdr|mrc|a|b] "
                    "[--digital combined|merged]]   (FILE.cf32.meta beside it)\n",
            argv[0]);
    return 2;
  }
  if (start_arg > 0) { start = start_arg; }
  FILE *in_b = NULL;
  SkimPipeline *pipe_ab = NULL;           /* --b: the band's phased pipeline */
  SkimBandCombine *bc = NULL;
  if (file_b) {
    if (!(in_b = fopen(file_b, "rb"))) {
      perror(file_b);
      return 2;
    }
    const SkimPipelineConfig pc = { .cw_engine = SKIM_CW_ENGINE_V4, .mode = SKIM_PIPELINE_MODE_CW,
                                    .phased = TRUE, .phase = &pcfg };
    pipe_ab = skim_pipeline_new(&pc);
    GError *perr = NULL;
    if (!skim_pipeline_start_offline(pipe_ab, &perr)) {
      fprintf(stderr, "the phased pipeline: %s\n", perr ? perr->message : "?");
      return 1;
    }
    bc = skim_band_combine_new(rate, 0);
  } else {
    merged = FALSE;
  }
  FILE *in = fopen(file, "rb");
  if (!in) {
    perror(file);
    return 2;
  }
  char *dir = g_dir_make_tmp("ionospotter-js8-replay-XXXXXX", NULL);
  const char *names[] = { "rx" };
  const SkimHdJs8Config cfg = { .submodes = bits, .lo_hz = 200, .hi_hz = 3500, .threads = threads,
                                .serve = serve, .clean_quality = clean, .dir = dir,
                                .decoder = decoder, .keep_wav = keep, .no_known = TRUE,
                                .band_merged = &merged, .spot = spot_cb, .cycle = cycle_cb };
  SkimHdJs8 *j = skim_hd_js8_new(&cfg, 1, names, &centre, (const double[]){ rate, rate });
  char *dials = skim_hd_js8_dials_text(j);
  printf("# %s: centre %.1f kHz, %.0f kHz, start %.3f; dials %s; %s, %s, clean q %.2f, %u threads%s\n",
         file, centre / 1e3, rate / 1e3, start, dials, subs, serve ? "serve" : "oneshot", clean,
         threads, file_b ? "; on both antennas" : "");
  if (file_b) { printf("# antenna B %s, phase %s, digital %s\n", file_b, skim_phase_mode_name(pcfg.mode), digital); }
  g_free(dials);
  const guint blk = (guint)(rate / 10);                 /* 100 ms */
  float *iq = g_new(float, 2 * blk), *iqb = g_new0(float, 2 * blk), *y = g_new(float, 2 * blk);
  float *ca = file_b ? g_new(float, 2 * 16384) : NULL, *cb = file_b ? g_new(float, 2 * 16384) : NULL;
  guint64 coef_next = 0;
  gboolean comb_on = FALSE;
  guint64 frames = 0;
  const gint64 t0 = g_get_monotonic_time();
  gint64 dsp_us = 0;
  size_t got;
  /* faster than real time, but every period decoded: each 6 s of IQ waits
   * for the decoders (live, a period they are still behind on is skipped) */
  const guint64 step = (guint64)(rate * 6);
  guint64 next = step;
  while ((got = fread(iq, 2 * sizeof(float), blk, in)) > 0) {
    frames += got;
    const gint64 t_end = (gint64)llround((start + (double)(frames - 1) / rate) * 1e6);
    const gint64 a = g_get_monotonic_time();
    if (in_b) {
      /* as headless_main.c's rx_iq2_cb: the pipeline, its digital
       * coefficients once a stream second, the combination (A itself
       * while they are A alone), and each antenna beside it */
      const size_t gb = fread(iqb, 2 * sizeof(float), got, in_b);
      if (gb < got) { memset(iqb + 2 * gb, 0, 2 * (got - gb) * sizeof(float)); }
      skim_pipeline_feed2(pipe_ab, iq, iqb, (guint)got, rate, centre);
      if (frames - got >= coef_next) {
        coef_next = frames - got + (guint64)rate;
        double first = 0, spacing = 0;
        const guint nc = skim_pipeline_phase_digi_coef(pipe_ab, ca, cb, 16384, &first, &spacing);
        gboolean only_a = TRUE;
        for (guint k = 0; k < nc && only_a; k++) {
          only_a = ca[2 * k] == 1.0f && ca[2 * k + 1] == 0.0f && cb[2 * k] == 0.0f && cb[2 * k + 1] == 0.0f;
        }
        const gboolean on = nc > 0 && !only_a;
        if (on) {
          if (!comb_on) { skim_band_combine_reset(bc); }
          skim_band_combine_set_weights(bc, ca, cb, nc, first, spacing);
        }
        comb_on = on;
      }
      const float *sum = iq;
      if (comb_on) {
        skim_band_combine_process(bc, iq, iqb, y, (guint)got);
        sum = y;
      }
      skim_hd_js8_push_at(j, 0, sum, (guint)got, t_end);
      skim_hd_js8_push_div(j, 0, SKIM_JS8_SRC_A, iq, (guint)got, t_end);
      skim_hd_js8_push_div(j, 0, SKIM_JS8_SRC_B, iqb, (guint)got, t_end);
    } else {
      skim_hd_js8_push_at(j, 0, iq, (guint)got, t_end);
    }
    dsp_us += g_get_monotonic_time() - a;
    if (frames >= next) {
      skim_hd_js8_drain(j);
      next += step;
    }
  }
  fclose(in);
  if (in_b) { fclose(in_b); }
  const double feed_s = dsp_us / 1e6;
  skim_hd_js8_drain(j);
  const double wall_s = (g_get_monotonic_time() - t0) / 1e6;
  char *all = skim_hd_js8_frames_json(j, 0, 0);
  char *st = skim_hd_js8_status_json(j);
  for (char *p = strstr(all, "{\"t\":"); p; p = strstr(p + 1, "{\"t\":")) {
    char *e = strchr(p, '}');
    printf("DEC %.*s\n", (int)(e - p + 1), p);
  }
  skim_hd_js8_free(j);                                  /* the kept helpers end */
  g_usleep(300 * 1000);                                 /* … and are reaped     */
  struct rusage ru;
  getrusage(RUSAGE_CHILDREN, &ru);
  const double child = ru.ru_utime.tv_sec + ru.ru_utime.tv_usec / 1e6 + ru.ru_stime.tv_sec +
                       ru.ru_stime.tv_usec / 1e6;
  printf("# %.0f s of IQ: the DSP %.1f s, all %.1f s wall; ionospotter-js8d %.1f s CPU; %u spots\n",
         frames / rate, feed_s, wall_s, child, nspots);
  printf("# status %s\n", st);
  g_free(all);
  g_free(st);
  if (pipe_ab) {
    skim_pipeline_stop(pipe_ab);
    skim_pipeline_free(pipe_ab);
    skim_band_combine_free(bc);
    g_free(ca);
    g_free(cb);
  }
  g_free(iqb);
  g_free(y);
  g_free(iq);
  char *rm = g_strdup_printf("rm -rf '%s'", dir);
  if (system(rm) != 0) { fprintf(stderr, "could not remove %s\n", dir); }
  g_free(rm);
  g_free(dir);
  return 0;
}
