/* drtty_encoder.h — the encoder of e04's DeepRTTY model: the shapes, the
 * weight pointers, and one entry per instruction set (conformer.inc,
 * compiled once per ISA by drtty_enc_{generic,sse,avx2}.c). drtty_kernel.h
 * is what the rest of the engine uses; this header is its private half.
 *
 * Plain data and declarations only: drtty_enc_avx2.c is compiled with
 * -mavx2 -mfma, so nothing here may be code the rest of the program shares.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#pragma once

#include <stddef.h>

#define DRTTY_D           144  /* model width                                   */
#define DRTTY_FF          288  /* FFN and the conv module's pointwise_in        */
#define DRTTY_HEADS         4
#define DRTTY_HEAD_DIM     36
#define DRTTY_HEAD_PAD     40  /* a head in whole 8-lane vectors (zero lanes)   */
#define DRTTY_ZD          160  /* the attention's output a frame: 4 × 40        */
#define DRTTY_LAYERS        4
#define DRTTY_DW_KERNEL    15
#define DRTTY_FEAT        192  /* the front end's 48 channels × 4 bins          */
#define DRTTY_CLASSES      33
#define DRTTY_CLASSES_PAD  48  /* the classifier padded to whole 16-lane blocks */

/* Every matrix is [in][out], the output channels contiguous. out_w is
 * [DRTTY_ZD][DRTTY_D]: each head's 36 rows, then 4 zero rows. */
typedef struct {
  const float *ffn1_ng, *ffn1_nb, *ffn1_w1, *ffn1_b1, *ffn1_w2, *ffn1_b2;
  const float *attn_ng, *attn_nb, *qkv_w, *qkv_b, *out_w, *out_b;
  const float *conv_ng, *conv_nb, *pwin_w, *pwin_b, *dw_w, *dw_b, *pwout_w, *pwout_b;
  const float *ffn2_ng, *ffn2_nb, *ffn2_w1, *ffn2_b1, *ffn2_w2, *ffn2_b2;
  const float *final_ng, *final_nb;
} DrttyLayer;

typedef struct {
  const float *proj_w, *proj_b, *proj_ng, *proj_nb;
  DrttyLayer   layer[DRTTY_LAYERS];
  const float *out_ng, *out_nb;
  const float *cls_w, *cls_b;          /* [144][48], [48]: columns 33.. zero */
} DrttyNet;

/* Scratch floats an encoder needs for T1 encoder frames. */
size_t drtty_work_floats(unsigned T1);

/* feat [T1][192] (the front end's output, c · 4 + f) and pe [T1][144] (the
 * position code) -> logits [T1][48] (before the log-softmax; columns 33..
 * unused). work: drtty_work_floats(T1) floats. */
typedef void (*DrttyEncodeFn)(const DrttyNet *net, const float *feat, const float *pe,
                              unsigned T1, float *logits, float *work);
/* Y [M][N] = X [M][K] W [K][N] + b (N a multiple of 16): the front end's
 * convs as im2col products. */
typedef void (*DrttyMatmulFn)(const float *X, unsigned M, unsigned K, const float *W,
                              unsigned N, const float *b, float *Y);

void drtty_encode_generic(const DrttyNet *, const float *, const float *, unsigned, float *, float *);
void drtty_encode_sse(const DrttyNet *, const float *, const float *, unsigned, float *, float *);
void drtty_encode_avx2(const DrttyNet *, const float *, const float *, unsigned, float *, float *);
void drtty_matmul_generic(const float *, unsigned, unsigned, const float *, unsigned, const float *, float *);
void drtty_matmul_sse(const float *, unsigned, unsigned, const float *, unsigned, const float *, float *);
void drtty_matmul_avx2(const float *, unsigned, unsigned, const float *, unsigned, const float *, float *);
