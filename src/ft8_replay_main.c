/* ionospotter-ft8-replay — a recorded IQ file (cf32 + .meta, as ionospotter-hpsdr-probe
 * and [record] write it) through the whole [ft8] (src/headless/ft8.c): the
 * DSP, the cycles on the recording's own clock, ionospotter-ft8d. Prints every
 * decode, the spots it would send, and the decoder's CPU time — the bench on
 * real air, and with --keep DIR the cycles' WAVs to run WSJT-X's own jt9 on.
 * Faster than real time, yet every cycle is decoded (no skips).
 *
 *   ionospotter-ft8-replay FILE.cf32 [--depth 1-3] [--threads N] [--no-ft4]
 *                      [--keep DIR] [--decoder PATH] [--start UNIX]
 *                      [--b B.cf32 [--phase MODE] [--digital combined|window|merged]]
 *
 * The start is the .meta's start_unix (else its "start:" to the second);
 * --start overrides it.
 *
 * --b: a band on both antennas, as the product runs it (docs/PHASING.md,
 * "The digital modes"): FILE is antenna A, B.cf32 antenna B of the same
 * samples ([record] of a phased band). A phased CW pipeline (CW v4, --phase
 * auto|mvdr|mrc|a|b, default auto) gives the band-level coefficients of the
 * digital modes, refreshed each stream second, and the combination is what
 * FT8/FT4 decode — with --digital ([phase] digital; default combined)
 *   window: each cycle's window is measured on B against A (a CYC line) and
 *           picks the combination's reference antenna there;
 *   merged: … and both antennas are decoded beside the combination, a
 *           message once: each DEC line says who decoded it ("src"), each
 *           CYC line what each of the three found.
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
#include "headless/ft8.h"

static guint nspots;
static GMutex lock;
static SkimPipeline *pipe_ab;           /* --b: the band's phased pipeline */

static void cycle_cb(const SkimHdFt8Cycle *c, gpointer user) {
  (void)user;
  /* as headless_main.c's ft8_cycle: the window's measure to the combiner */
  if (pipe_ab && !c->merged) { skim_pipeline_phase_ref_hint(pipe_ab, c->lo_hz, c->hi_hz, c->win_ba_db); }
  char a[G_ASCII_DTOSTR_BUF_SIZE] = "null", b[G_ASCII_DTOSTR_BUF_SIZE] = "null";
  if (!isnan(c->snr_ba_db)) { g_ascii_formatd(a, sizeof a, "%.1f", c->snr_ba_db); }
  if (!isnan(c->win_ba_db)) { g_ascii_formatd(b, sizeof b, "%.1f", c->win_ba_db); }
  g_mutex_lock(&lock);
  printf("CYC {\"t\":%" G_GINT64_FORMAT ",\"mode\":\"%s\",\"dial\":%.0f,\"merged\":%s,\"n\":[%u,%u,%u,%u,%u,%u,%u,%u],"
         "\"snr_ba_db\":%s,\"snr_n\":%u,\"win_ba_db\":%s,\"win_bins\":%u}\n",
         c->start_ms, c->mode, c->dial_hz, c->merged ? "true" : "false", c->n[0], c->n[1], c->n[2],
         c->n[3], c->n[4], c->n[5], c->n[6], c->n[7], a, c->snr_n, b, c->win_bins);
  g_mutex_unlock(&lock);
}

static void spot_cb(const char *call, const char *mode, double freq_hz, int snr, gboolean cq,
                    const char *band, const char *grid, gint64 t, const char *msg, gpointer user) {
  (void)user; (void)t; (void)msg;
  g_mutex_lock(&lock);
  printf("SPOT %-12s %s %9.1f kHz %4d dB %s %s %s\n", call, mode, freq_hz / 1e3, snr, cq ? "CQ" : "DE",
         band, grid && *grid ? grid : "-");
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
  const char *file = NULL, *keep = NULL, *decoder = NULL, *file_b = NULL, *digital = "combined";
  guint depth = 2, threads = 2;
  guint8 div = SKIM_FT8_DIV_OFF;
  SkimCombinerConfig pcfg;
  skim_combiner_config_default(&pcfg);
  gboolean usage = FALSE;
  gboolean ft4 = TRUE;
  double start = 0, start_arg = 0;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--depth") && i + 1 < argc) { depth = (guint)atoi(argv[++i]); }
    else if (!strcmp(argv[i], "--threads") && i + 1 < argc) { threads = (guint)atoi(argv[++i]); }
    else if (!strcmp(argv[i], "--keep") && i + 1 < argc) { keep = argv[++i]; }
    else if (!strcmp(argv[i], "--decoder") && i + 1 < argc) { decoder = argv[++i]; }
    else if (!strcmp(argv[i], "--start") && i + 1 < argc) { start_arg = g_ascii_strtod(argv[++i], NULL); }
    else if (!strcmp(argv[i], "--no-ft4")) { ft4 = FALSE; }
    else if (!strcmp(argv[i], "--b") && i + 1 < argc) { file_b = argv[++i]; }
    else if (!strcmp(argv[i], "--phase") && i + 1 < argc) { usage |= !skim_phase_mode_parse(argv[++i], &pcfg.mode); }
    else if (!strcmp(argv[i], "--digital") && i + 1 < argc) {
      digital = argv[++i];
      if (!strcmp(digital, "window")) { div = SKIM_FT8_DIV_WINDOW; }
      else if (!strcmp(digital, "merged")) { div = SKIM_FT8_DIV_MERGED; }
      else { usage |= strcmp(digital, "combined") != 0; }
    }
    else if (!file) { file = argv[i]; }
  }
  double centre = 0, rate = 0;
  if (usage || !file || !meta(file, &centre, &rate, &start)) {
    fprintf(stderr, "usage: %s FILE.cf32 [--depth 1-3] [--threads N] [--no-ft4] [--keep DIR] "
                    "[--decoder PATH] [--start UNIX] [--b B.cf32 [--phase auto|mvdr|mrc|a|b] "
                    "[--digital combined|window|merged]]   (FILE.cf32.meta beside it)\n", argv[0]);
    return 2;
  }
  FILE *in_b = NULL;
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
    div = SKIM_FT8_DIV_OFF;
  }
  if (start_arg > 0) { start = start_arg; }
  FILE *in = fopen(file, "rb");
  if (!in) {
    perror(file);
    return 2;
  }
  char *dir = g_dir_make_tmp("ionospotter-ft8-replay-XXXXXX", NULL);
  const char *names[] = { "rx" };
  const SkimHdFt8Config cfg = { .ft8 = TRUE, .ft4 = ft4, .depth = depth, .lo_hz = 200,
                                .hi_hz = 3500, .threads = threads, .dir = dir,
                                .decoder = decoder, .keep_wav = keep, .spot = spot_cb,
                                .band_div = &div, .cycle = cycle_cb };
  SkimHdFt8 *f = skim_hd_ft8_new(&cfg, 1, names, &centre, (const double[]){ rate, rate });
  char *dials = skim_hd_ft8_dials_text(f);
  printf("# %s: centre %.1f kHz, %.0f kHz, start %.3f; dials %s; depth %u, %u threads%s\n", file,
         centre / 1e3, rate / 1e3, start, dials, depth, threads, file_b ? "; on both antennas" : "");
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
  /* faster than real time, but every cycle decoded: each 7.5 s of IQ waits
   * for the decoders (live, a cycle they are still behind on is skipped) */
  const guint64 step = (guint64)(rate * 7.5);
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
      skim_hd_ft8_push_at(f, 0, sum, (guint)got, t_end);
      skim_hd_ft8_push_div(f, 0, SKIM_FT8_SRC_A, iq, (guint)got, t_end);
      skim_hd_ft8_push_div(f, 0, SKIM_FT8_SRC_B, iqb, (guint)got, t_end);
    } else {
      skim_hd_ft8_push_at(f, 0, iq, (guint)got, t_end);
    }
    dsp_us += g_get_monotonic_time() - a;
    if (frames >= next) {
      skim_hd_ft8_drain(f);
      next += step;
    }
  }
  fclose(in);
  if (in_b) { fclose(in_b); }
  const double feed_s = dsp_us / 1e6;
  skim_hd_ft8_drain(f);
  const double wall_s = (g_get_monotonic_time() - t0) / 1e6;
  char *all = skim_hd_ft8_decodes_json(f, 0, 0);
  char *st = skim_hd_ft8_status_json(f);
  /* the decodes, one a line */
  for (char *p = strstr(all, "{\"t\":"); p; p = strstr(p + 1, "{\"t\":")) {
    char *e = strchr(p, '}');
    printf("DEC %.*s\n", (int)(e - p + 1), p);
  }
  struct rusage ru;
  getrusage(RUSAGE_CHILDREN, &ru);
  const double child = ru.ru_utime.tv_sec + ru.ru_utime.tv_usec / 1e6 + ru.ru_stime.tv_sec +
                       ru.ru_stime.tv_usec / 1e6;
  printf("# %.0f s of IQ: the DSP %.1f s, all %.1f s wall; ionospotter-ft8d %.1f s CPU; %u spots\n",
         frames / rate, feed_s, wall_s, child, nspots);
  printf("# status %s\n", st);
  g_free(all);
  g_free(st);
  if (pipe_ab) {                                        /* what the windows decided */
    SkimPipelinePhaseWin win[SKIM_PIPELINE_WIN_MAX];
    const guint nw = skim_pipeline_phase_wins(pipe_ab, win, G_N_ELEMENTS(win));
    for (guint k = 0; k < nw; k++) {
      printf("# window %.1f-%.1f kHz: B %+.1f dB against A over %u cycles, the reference %s\n",
             win[k].lo_hz / 1e3, win[k].hi_hz / 1e3, win[k].ba_db, win[k].n,
             win[k].ref < 0 ? "its group's" : win[k].ref ? "antenna B" : "antenna A");
    }
  }
  skim_hd_ft8_free(f);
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
