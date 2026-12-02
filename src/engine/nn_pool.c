/* nn_pool.c — see nn_pool.h. Lifted out of decode_cw_v4.c (its pool_ensure
 * and job_run's queue), so the DeepRTTY engine shares it.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "nn_pool.h"

typedef struct {
  SkimNnTaskFn fn;
  gpointer     data;
} Task;

static GThreadPool *g_pool;
static gsize        g_once;
static guint        g_cfg;           /* skim_nn_pool_set_workers           */
static guint        g_workers;       /* what the pool started with         */

static guint wanted(void) {
  return g_cfg > 0 ? MIN(g_cfg, 256u) : MAX(g_get_num_processors() / 2, 1u);
}

void skim_nn_pool_set_workers(guint n) { g_cfg = n; }

guint skim_nn_pool_workers(void) { return g_workers ? g_workers : wanted(); }

static void run(gpointer data, gpointer user) {
  (void)user;
  Task *t = data;
  t->fn(t->data);
  g_free(t);
}

void skim_nn_pool_push(SkimNnTaskFn fn, gpointer data) {
  if (g_once_init_enter(&g_once)) {
    g_workers = wanted();
    g_pool = g_thread_pool_new(run, NULL, (gint)g_workers, TRUE, NULL);
    g_once_init_leave(&g_once, 1);
  }
  Task *t = g_new(Task, 1);
  t->fn = fn;
  t->data = data;
  g_thread_pool_push(g_pool, t, NULL);
}

guint skim_nn_pool_unprocessed(void) { return g_pool ? g_thread_pool_unprocessed(g_pool) : 0; }
