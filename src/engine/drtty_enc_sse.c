/* drtty_enc_sse.c — the DeepRTTY encoder on SSE2, x86-64's baseline. Each
 * 8-lane vector is two __m128 of the 16 registers: GEMM blocks of 2 rows,
 * one query an attention block (a head is 5 vectors), the depthwise conv
 * 3 vectors a pass. No FMA: a · b + c rounds twice.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "drtty_cf.h"

#if defined(__SSE2__)

#include "nn_v8_sse.h"

#define CF_ENCODE   drtty_encode_sse
#define CF_MATMUL   drtty_matmul_sse
#define CF_ROWS     2
#define CF_ATT_ROWS 1
#define CF_DW_VECS  3
#include "conformer.inc"

#else

void drtty_encode_sse(const DrttyNet *n, const float *f, const float *p, unsigned t, float *l,
                      float *w) { (void)n; (void)f; (void)p; (void)t; (void)l; (void)w; }
void drtty_matmul_sse(const float *x, unsigned m, unsigned k, const float *w, unsigned n,
                      const float *b, float *y) {
  (void)x; (void)m; (void)k; (void)w; (void)n; (void)b; (void)y;
}

#endif
