/* drtty_enc_avx2.c — the DeepRTTY encoder on AVX2 + FMA (8 lanes, one
 * __m256). Compiled with -mavx2 -mfma in the same library as CW v4's;
 * drtty_kernel.c runs it only where the CPU has both. A head is 5 vectors,
 * so an attention block takes 2 queries (10 accumulators and the 5 values
 * in the 16 registers); the depthwise conv 9 vectors a pass.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "drtty_cf.h"

#if defined(__AVX2__) && defined(__FMA__)

#include "nn_v8_avx2.h"

#define CF_ENCODE   drtty_encode_avx2
#define CF_MATMUL   drtty_matmul_avx2
#define CF_ATT_ROWS 2
#define CF_DW_VECS  9
#include "conformer.inc"

#else

void drtty_encode_avx2(const DrttyNet *n, const float *f, const float *p, unsigned t, float *l,
                       float *w) { (void)n; (void)f; (void)p; (void)t; (void)l; (void)w; }
void drtty_matmul_avx2(const float *x, unsigned m, unsigned k, const float *w, unsigned n,
                       const float *b, float *y) {
  (void)x; (void)m; (void)k; (void)w; (void)n; (void)b; (void)y;
}

#endif
