/* drtty_front.h — the DeepRTTY network's input from IQ: e04's spectrogram
 * (rtty_stream.py audio_to_spectrogram) built on a channel's complex
 * baseband instead of 3200 S/s audio.
 *
 * e04's model reads the 13 bins of 25 Hz from 650 to 950 Hz of real audio at
 * 3200 S/s (fft 128, a periodic Hann of 96 centred in it, a frame every 24
 * samples = 7.5 ms), the pair centred at 800 Hz with mark at 715 and space at
 * 885 Hz (LSB audio: the mark low). Here the input is complex at 800 S/s —
 * a quarter of the model's rate, the DeepRTTY pipeline's channel (a bank of
 * 400 Hz spacing) — mixed so the pair's centre is at 0 Hz; a frame every 6
 * samples (7.5 ms) is the DFT of the last 24 under a periodic Hann of 24
 * (the model's window sampled every 4th point, exactly), at the 13 bins
 * k = −6 … +6 (25 Hz each, as the model's). The magnitudes are the model's
 * up to one constant, which its normalisation divides out.
 *
 * The bins are laid out as the model expects them: bin 0 is the model's
 * 650 Hz. On the air the mark is the higher RF frequency (+85 Hz in the
 * true-orientation baseband), so a normal station's bins are taken from
 * +150 Hz down to −150 Hz; a reversed one's (the mark low) from −150 up.
 *
 * Also e04's own front end on real 3200 S/s audio (the reference the tools
 * compare against: center=True, reflect padding, the same normalisation).
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#pragma once

#include <complex.h>
#include <glib.h>

G_BEGIN_DECLS

#define SKIM_DRTTY_IQ_RATE   800.0     /* the channel's complex rate, S/s     */
#define SKIM_DRTTY_IQ_HOP    6         /* IQ samples a frame (7.5 ms)         */
#define SKIM_DRTTY_IQ_WIN    24        /* IQ samples under a frame's window   */

typedef struct _SkimDrttyFront SkimDrttyFront;

/* ring_frames: the frames kept (a window of 12 s is 1601). */
SkimDrttyFront *skim_drtty_front_new(guint ring_frames);
void            skim_drtty_front_free(SkimDrttyFront *f);

/* The pair's centre, Hz from the channel's centre (the mixer follows it
 * with a continuous phase), and its polarity (TRUE = reversed: the mark
 * below the space on the air). */
void skim_drtty_front_set_pair(SkimDrttyFront *f, double centre_hz, gboolean reversed);

/* n complex samples at 800 S/s; returns the frames finished. */
guint skim_drtty_front_push(SkimDrttyFront *f, const float complex *iq, guint n);

/* Frames made since the start (the newest has index frames − 1). Frame j is
 * IQ samples [6 j, 6 j + 24): its window is centred on IQ sample 6 j + 12,
 * 7.5 ms (24 model samples) after frame j − 1's. */
guint64 skim_drtty_front_frames(const SkimDrttyFront *f);

/* Copies frames [first, first + n) (absolute indices, still in the ring) to
 * tile [n][13] as magnitudes (not normalised). FALSE: not all in the ring. */
gboolean skim_drtty_front_tile(const SkimDrttyFront *f, guint64 first, guint n, float *tile);

/* The same frames from a stretch of IQ at once (a window): frame j from
 * iq[6 j … 6 j + 24), the mixer's phase 0 at iq[0]; at most max_frames.
 * tile [frames][13], magnitudes (not normalised); returns the frames. */
guint skim_drtty_tile_from_iq(const float complex *iq, guint n, double centre_hz,
                              gboolean reversed, guint max_frames, float *tile);

/* e04's audio_to_spectrogram on real audio at 3200 S/s: frames
 * [1 + n / 24][13], magnitudes (not normalised); returns the frame count.
 * The reference for the tools (center=True, reflect padding by 64). */
guint skim_drtty_spectrogram_ref(const float *audio, guint n, float *out);

G_END_DECLS
