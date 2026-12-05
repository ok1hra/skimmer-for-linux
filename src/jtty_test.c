/* jtty_test.c — the jtty gate: WSJT-X's own modulator (ionospotter-sjtty) makes a
 * JTTY transmission, it goes up into a band's IQ (96 kHz, the dial 20 kHz
 * above the centre, as USB), through digi_rx's stream and ionospotter-jttyd, and
 * the sender comes back as a spot at the dial + its audio frequency. Also the
 * helper's line and the sender's patterns.
 *
 *   ionospotter-jtty-test <ionospotter-jttyd> <ionospotter-sjtty>
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include <glib.h>
#include <glib/gstdio.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "headless/jtty.h"

static int fails;
static void check(const char *what, gboolean ok) {
  g_print("  %s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) { fails++; }
}

static char got_call[20];
static double got_hz;
static gboolean got_cq;
static int got_n;
static void on_spot(const char *call, double freq_hz, int snr_db, gboolean cq, const char *band, gint64 t,
                    const char *msg, gpointer user) {
  (void)snr_db; (void)band; (void)t; (void)user; (void)msg;
  g_strlcpy(got_call, call, sizeof got_call);
  got_hz = freq_hz;
  got_cq = cq;
  got_n++;
}

int main(int argc, char **argv) {
  if (argc < 3) { g_printerr("usage: %s <ionospotter-jttyd> <ionospotter-sjtty>\n", argv[0]); return 2; }
  SkimJttyUpdate u;
  check("the helper's line read: id, state, freq, snr, start, latest, text",
        skim_jtty_parse_line("U 7 1 1498.500 -11 0.500667 8.053333 CQ CQ DE OK1HRA OK1HRA K", &u) &&
        u.id == 7 && u.state == 1 && fabs(u.freq - 1498.5) < 1e-6 && u.snr == -11 &&
        strcmp(u.text, "CQ CQ DE OK1HRA OK1HRA K") == 0 && !skim_jtty_parse_line("junk", &u));
  char c[20];
  gboolean cq;
  check("senders: DE CALL (after CQ: a CQ), CQ KA1ABC CQ, CQ TEST CALL, CALL CQ; none in an exchange",
        skim_jtty_sender("CQ CQ DE OK1HRA OK1HRA K", c, sizeof c, &cq) && !strcmp(c, "OK1HRA") && cq &&
        skim_jtty_sender("WB9XYZ DE KA1ABC", c, sizeof c, &cq) && !strcmp(c, "KA1ABC") && !cq &&
        skim_jtty_sender("CQ KA1ABC CQ", c, sizeof c, &cq) && !strcmp(c, "KA1ABC") && cq &&
        skim_jtty_sender("CQ TEST OK1ABC OK1ABC", c, sizeof c, &cq) && !strcmp(c, "OK1ABC") &&
        skim_jtty_sender("TU KA1ABC CQ", c, sizeof c, &cq) && !strcmp(c, "KA1ABC") &&
        !skim_jtty_sender("599 057", c, sizeof c, &cq) && !skim_jtty_sender("CQ CQ", c, sizeof c, &cq));
  check("dials: 20 m's inside 96 kHz from 14 070 kHz, not inside 48 kHz",
        skim_jtty_covers(14070000, 96000, 14090000) && !skim_jtty_covers(14070000, 48000, 14090000));

  /* the transmission: WSJT-X's sjtty, at 1500 Hz, -10 dB in 2500 Hz */
  char *dir = g_dir_make_tmp("jtty-gate-XXXXXX", NULL);
  char *sj = g_canonicalize_filename(argv[2], NULL), *jd = g_canonicalize_filename(argv[1], NULL);
  char *cmd = g_strdup_printf("cd '%s' && '%s' 'CQ CQ DE OK1HRA OK1HRA K' 1500 0.5 0.0 1 384 1 -10 >/dev/null 2>&1",
                              dir, sj);
  const int rc = system(cmd);
  g_free(cmd);
  char *wav = g_build_filename(dir, "000000_000001.wav", NULL), *data = NULL;
  gsize len = 0;
  check("sjtty made the WAV", rc == 0 && g_file_get_contents(wav, &data, &len, NULL) && len > 44);
  if (!data) { return 1; }
  const gint16 *a = (const gint16 *)(data + 44);
  const guint na = (guint)((len - 44) / 2);

  /* up into the IQ: 12 → 96 kHz (linear), then 20 kHz above the centre */
  const double rate = 96000, centre = 14070000, dial = 14090000, off = dial - centre;
  const char *names[] = { "20m" };
  const double centres[] = { centre }, rates[] = { rate };
  const gboolean on[] = { TRUE };
  SkimHdJttyConfig cfg = { .band_on = on, .decoder = jd, .spot = on_spot };
  SkimHdJtty *j = skim_hd_jtty_new(&cfg, 1, names, centres, rates);
  check("the band holds its dial", skim_hd_jtty_band_used(j, 0));
  const guint blk = 960;                              /* 10 ms */
  float *iq = g_new(float, 2 * blk);
  const guint total = na * 8 + (guint)(10 * rate);     /* 10 s of silence after it */
  gint64 t_us = g_get_real_time();
  double ph = 0;
  const double dph = 2 * G_PI * off / rate;
  for (guint i0 = 0; i0 < total; i0 += blk) {
    for (guint k = 0; k < blk; k++) {
      const guint i = i0 + k;
      double s = 0;
      if (i / 8 + 1 < na) {
        const double f = (i % 8) / 8.0;
        s = ((1 - f) * a[i / 8] + f * a[i / 8 + 1]) / 32768.0;
      }
      iq[2 * k] = (float)(s * cos(ph));
      iq[2 * k + 1] = (float)(s * sin(ph));
      ph += dph;
      if (ph > G_PI) { ph -= 2 * G_PI; }
    }
    t_us += (gint64)(blk * 1e6 / rate);
    skim_hd_jtty_push_at(j, 0, iq, blk, t_us);
  }
  skim_hd_jtty_free(j);                               /* the helper's last window, its lines */
  g_print("  spot: %s %.1f Hz %s (%d)\n", got_call, got_hz, got_cq ? "CQ" : "DE", got_n);
  check("the sender spotted once: OK1HRA, CQ, at the dial + ~1500 Hz",
        got_n == 1 && !strcmp(got_call, "OK1HRA") && got_cq && fabs(got_hz - (dial + 1547)) < 60);
  g_free(iq);
  g_free(data);
  g_unlink(wav);
  g_rmdir(dir);
  g_free(wav);
  g_free(dir);
  g_print(fails ? "FAIL (%d)\n" : "PASS\n", fails);
  return fails ? 1 : 0;
}
