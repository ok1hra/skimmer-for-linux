/* drtty_bench_main.c — ionospotter-drtty-bench: what the DeepRTTY network
 * costs on this machine. Runs windows of an RTTY-like tile (W s, default
 * 12: e04's window) through the built-in net on every encoder this CPU
 * has, on 1 and on N threads at once, and says per encoder:
 *   - ms a window, windows a second per thread and for all N;
 *   - RTTY pairs carried in real time (one window per pair every step S s,
 *     default 4): windows/s × S;
 *   - CPU per pair and second of audio (ms/s).
 * The network only (with the normalisation outside the timing); the attention
 * grows with the window's square, so --win 8 shows what a shorter window
 * saves.
 *
 *   ionospotter-drtty-bench [--secs 3] [--threads N] [--win 12] [--step 4] [--isa auto|avx2|sse|generic]
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "engine/drtty_kernel.h"

#include <glib.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct {
  const SkimDrttyNet *net;
  SkimDcw4Isa        isa;
  const float       *tile;
  guint              T;
  gint64             until;     /* monotonic µs */
  guint              windows;
  double             cpu_s;
} Job;

static double thread_cpu_s(void) {
  struct timespec ts;
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
  return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static gpointer worker(gpointer p) {
  Job *j = p;
  float *logp = g_new(float, (gsize)skim_drtty_output_frames(j->T) * SKIM_DRTTY_CLASSES);
  skim_drtty_net_run(j->net, j->tile, j->T, logp, j->isa);      /* warm the scratch */
  const double c0 = thread_cpu_s();
  while (g_get_monotonic_time() < j->until) {
    skim_drtty_net_run(j->net, j->tile, j->T, logp, j->isa);
    j->windows++;
  }
  j->cpu_s = thread_cpu_s() - c0;
  g_free(logp);
  return NULL;
}

/* windows a second on n threads for secs; *cpu_ms: CPU ms a window */
static double run(const SkimDrttyNet *net, SkimDcw4Isa isa, const float *tile, guint T, guint n,
                  double secs, double *cpu_ms) {
  Job *jobs = g_new0(Job, n);
  GThread **th = g_new(GThread *, n);
  const gint64 t0 = g_get_monotonic_time();
  for (guint i = 0; i < n; i++) {
    jobs[i] = (Job){ net, isa, tile, T, t0 + (gint64)(secs * 1e6), 0, 0 };
    th[i] = g_thread_new("drtty-bench", worker, &jobs[i]);
  }
  guint w = 0;
  double cpu = 0;
  for (guint i = 0; i < n; i++) {
    g_thread_join(th[i]);
    w += jobs[i].windows;
    cpu += jobs[i].cpu_s;
  }
  const double wall = (g_get_monotonic_time() - t0) * 1e-6;
  *cpu_ms = w ? cpu * 1e3 / w : 0;
  g_free(jobs);
  g_free(th);
  return w / wall;
}

int main(int argc, char **argv) {
  double secs = 3, win = 12, step = 4;
  int threads = (int)g_get_num_processors();
  char *isa_name = NULL;
  GOptionEntry opts[] = {
    { "secs", 0, 0, G_OPTION_ARG_DOUBLE, &secs, "seconds per measurement (3)", "S" },
    { "threads", 0, 0, G_OPTION_ARG_INT, &threads, "threads at once (all CPUs)", "N" },
    { "win", 0, 0, G_OPTION_ARG_DOUBLE, &win, "window, s (12, e04's)", "W" },
    { "step", 0, 0, G_OPTION_ARG_DOUBLE, &step, "a pair's window every S s (4)", "S" },
    { "isa", 0, 0, G_OPTION_ARG_STRING, &isa_name, "one encoder only", "auto|avx2|sse|generic" },
    { NULL, 0, 0, 0, NULL, NULL, NULL },
  };
  GOptionContext *ctx = g_option_context_new("— the DeepRTTY network on this CPU");
  g_option_context_add_main_entries(ctx, opts, NULL);
  GError *err = NULL;
  if (!g_option_context_parse(ctx, &argc, &argv, &err)) {
    fprintf(stderr, "%s\n", err->message);
    return 2;
  }
  g_option_context_free(ctx);
  SkimDcw4Isa only = SKIM_DCW4_ISA_AUTO;
  if (isa_name && !skim_dcw4_isa_from_name(isa_name, &only)) {
    fprintf(stderr, "--isa %s: not auto, avx2, sse or generic\n", isa_name);
    return 2;
  }
  threads = CLAMP(threads, 1, 256);
  SkimDrttyNet *net = skim_drtty_net_new_builtin(SKIM_DCW4_ISA_AUTO, &err);
  if (!net) {
    fprintf(stderr, "the built-in net: %s\n", err->message);
    return 1;
  }

  /* an RTTY-like tile: mark and space bins (3 and 9 of 13) taking turns
   * at 45.45 Bd over noise, normalised as the engine does */
  const guint T = (guint)lround(win * SKIM_DRTTY_RATE / SKIM_DRTTY_HOP) + 1;
  float *tile = g_new(float, (gsize)T * SKIM_DRTTY_BINS);
  guint64 r = 88172645463325252ull;
  for (guint t = 0; t < T; t++) {
    const gboolean mark = ((guint)(t * 0.0075 * 45.45) * 2654435761u >> 7) & 1;
    for (guint b = 0; b < SKIM_DRTTY_BINS; b++) {
      r ^= r << 13; r ^= r >> 7; r ^= r << 17;
      const double noise = (double)(r >> 11) / 9007199254740992.0;
      tile[t * SKIM_DRTTY_BINS + b] =
          (float)(noise + ((mark && b == 3) || (!mark && b == 9) ? 6.0 : 0.0));
    }
  }
  skim_drtty_normalize(tile, T);

  char *cpu = NULL;
  if (g_file_get_contents("/proc/cpuinfo", &cpu, NULL, NULL)) {
    char *m = strstr(cpu, "model name");
    char *e = m ? strchr(m, '\n') : NULL;
    if (m && e) { printf("CPU: %.*s, %u threads\n", (int)(e - m - 13), m + 13, g_get_num_processors()); }
    g_free(cpu);
  }
  printf("window %.1f s (%u frames), a pair's window every %.1f s, %.0f s a measurement\n\n",
         win, T, step, secs);
  printf("%-8s %9s %10s | %3s %10s %11s %13s\n", "encoder", "ms/window", "windows/s", "N",
         "windows/s", "pairs", "ms CPU per s");
  SkimDcw4Isa have[3];
  const guint n = skim_dcw4_isas_available(have);
  for (guint i = 0; i < n; i++) {
    if (only != SKIM_DCW4_ISA_AUTO && have[i] != only) { continue; }
    double c1, cn;
    const double w1 = run(net, have[i], tile, T, 1, secs, &c1);
    const double wn = run(net, have[i], tile, T, (guint)threads, secs, &cn);
    printf("%-8s %9.2f %10.0f | %3d %10.0f %11.0f %13.2f\n", skim_dcw4_isa_name(have[i]), c1,
           w1, threads, wn, wn * step, cn / step);
  }
  printf("\npairs = RTTY pairs the N threads carry in real time (windows/s × step);\n"
         "ms CPU per s = one pair's network cost per second of audio, at N threads.\n");
  g_free(tile);
  skim_drtty_net_free(net);
  return 0;
}
