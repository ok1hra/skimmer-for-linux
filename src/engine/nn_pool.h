/* nn_pool.h — the one pool of worker threads the neural decoders share
 * (CW v4's windows, the DeepRTTY engine's): each band's pipeline thread
 * queues a window and goes on, a worker runs the network. One pool, so
 * two engines on different bands do not each take the CPU's threads.
 *
 * Its size: skim_nn_pool_set_workers before the first task ([decode]
 * v4_workers, SKIM_DCW4_WORKERS — CW v4's knobs, kept), else half the CPUs.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

typedef void (*SkimNnTaskFn)(gpointer data);

/* The workers the pool starts with (taken at the first task; later calls
 * change nothing). 0 = half the CPUs. */
void  skim_nn_pool_set_workers(guint n);
/* The pool's workers (what it has, or will start with). */
guint skim_nn_pool_workers(void);
/* Runs fn(data) on a worker. */
void  skim_nn_pool_push(SkimNnTaskFn fn, gpointer data);
/* Tasks queued and not started. */
guint skim_nn_pool_unprocessed(void);

G_END_DECLS
