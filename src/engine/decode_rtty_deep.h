/* decode_rtty_deep.h — the DeepRTTY engine (rtty:deep): e04's DeepRTTY
 * network on each RTTY pair a channel holds.
 *
 * Per channel (complex baseband at 800 S/s from the 400-Hz-spaced bank):
 *   pair finder   rtty_pairscan.c — a pair whose centre is within ±220 Hz
 *                 of the channel's (its own; the neighbour owns the rest),
 *                 acquired lower than the classic engine's (the network
 *                 reads below its squelch), released after a hangover;
 *   windows       the network reads the last 12 s of the channel's IQ
 *                 (drtty_front.c: mixed to the pair's centre, 13 bins of
 *                 25 Hz), from 1 s before the acquisition on, a window
 *                 every hop s (4…10.5, skim_decode_rtty_deep_set_hop), one
 *                 more when the pair is released; on the shared worker
 *                 pool (nn_pool.c), SKIM_DRTTY_SYNC=1 inline;
 *   squelch       the network itself: a pair whose first window reads no
 *                 token over 0.5 is let go and the channel rests (10 s,
 *                 doubling to 60 while that repeats); two windows of
 *                 nothing in a row end a pair that did read;
 *   polarity      read normal first (the mark on the higher RF tone, as on
 *                 the air); a strong pair (13 dB) read unsure — under 80 %
 *                 of its tokens over 0.9 — is tried reversed and keeps the
 *                 polarity with more sure tokens; a pair back within 20 Hz
 *                 in 10 min keeps its last;
 *   read-out      e04's tokens and overlap merger (drtty_merge.c), one
 *                 ITA2 decoder a pair (unshift on space; CR/LF a space).
 * Text leaves as the merger commits it — a hop or two behind the air.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#pragma once

#include "callev.h"
#include "decode.h"

G_BEGIN_DECLS

const SkimDecodeBackend *skim_decode_rtty_deep(void);

/* The network loads (built in, so it should); FALSE + *why (static). */
gboolean skim_decode_rtty_deep_available(const char **why);

/* Seconds between a pair's windows (4 … 10.5; e04's 8 by default — the
 * merger needs two characters of overlap past both edge guards, so 10.67
 * at most). Before the first channel. */
void   skim_decode_rtty_deep_set_hop(double s);
double skim_decode_rtty_deep_hop(void);

/* The bank's channel spacing this engine wants (Hz). */
#define SKIM_RTTY_DEEP_CHAN_HZ 400.0

/* The evidence extractor's words (callev.h, skim_callev_new_rtty), as CW
 * v4's: a pipeline that runs it turns them on (counted); while on, each
 * word that leaves a DeepRTTY decoder carries a word_id (SkimDecode) and
 * waits under it for the pipeline to take it (yours to free or feed) — a
 * word nobody takes goes after a minute. The record: the word as read (A–Z
 * 0–9 / ? - only), the call reader's call (drtty_kws.c), the characters'
 * frames, the network's rows under it (q = round(−4 logp), 33 classes,
 * 66.67 frames a second), the pair's centre and level. */
void            skim_decode_rtty_deep_words(gboolean on);
/* The word dump (SKIM_DRTTY_WTAP's record) to path, appended and flushed a
 * line at a time — [datalog]. Before the first decoder; the environment
 * variable wins. */
void            skim_decode_rtty_deep_set_wtap(const char *path);
SkimCallevWord *skim_decode_rtty_deep_take_word(guint64 id);

typedef struct {
  guint64 windows;          /* networks run (both polarities: 2)       */
  guint64 cpu_ns;           /* their CPU                               */
  guint   pairs;            /* pairs held now                          */
} SkimRttyDeepStats;

void skim_decode_rtty_deep_stats(SkimRttyDeepStats *out);

G_END_DECLS
