/* dcw4_ref_main.c — ionospotter-dcw4-ref TILE LOGP: a tile (float32
 * [T][3], little-endian, normalised) through CW v4's network on the
 * plain-array encoder, its log-probabilities ([ceil(T/2)][42] float32) to
 * LOGP. The reference the web page's JavaScript port of the network
 * (web/cw/deepcw-net.js) is held to (gate cw-palette-net).
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "engine/dcw4_kernel.h"

#include <stdio.h>

int main(int argc, char **argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: %s TILE LOGP\n", argv[0]);
    return 2;
  }
  GError *e = NULL;
  SkimDcw4Net *n = skim_dcw4_net_new_builtin(SKIM_DCW4_ISA_GENERIC, &e);
  if (!n) {
    fprintf(stderr, "%s\n", e->message);
    return 1;
  }
  gchar *buf = NULL;
  gsize len = 0;
  if (!g_file_get_contents(argv[1], &buf, &len, &e)) {
    fprintf(stderr, "%s\n", e->message);
    return 1;
  }
  const guint T = (guint)(len / (3 * sizeof(float)));
  const guint T1 = skim_dcw4_output_frames(T);
  float *lp = g_new(float, (gsize)T1 * SKIM_DCW4_CLASSES);
  skim_dcw4_net_run(n, (const float *)buf, T, lp, SKIM_DCW4_ISA_GENERIC);
  const gboolean ok = g_file_set_contents(argv[2], (const char *)lp,
                                          (gssize)((gsize)T1 * SKIM_DCW4_CLASSES * sizeof(float)), &e);
  if (!ok) { fprintf(stderr, "%s\n", e->message); }
  g_free(lp);
  g_free(buf);
  skim_dcw4_net_free(n);
  return ok ? 0 : 1;
}
