/* drtty_kernel.c — see drtty_kernel.h.
 *
 * The blob reader, the QDQ front end (plain loops and im2col products), the
 * position code and the log-softmax head; the encoder is conformer.inc
 * (drtty_enc_*.c). Built with -ffp-contract=off: the front end must round
 * as ONNX Runtime does (the first GroupNorm feeds a uint8 quantiser, so a
 * last-bit difference moves a feature a whole 0.025 step). The front end's
 * arithmetic is CW v4's (dcw4_kernel.c, after SDRIAK's measurements against
 * ONNX Runtime): each conv an im2col product in (input channel, time,
 * frequency) tap order, one FMA chain from zero as MLAS's SGEMM; each
 * GroupNorm as ONNX Runtime's InstanceNormalization with Eigen's sums.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "drtty_kernel.h"
#include "drtty_encoder.h"
#include "dcw4_encoder.h"            /* dcw4_avx2_compiled, dcw4_sse_compiled */

#include <gio/gio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__) || defined(__i386__)
#include <xmmintrin.h>
#define DRTTY_X86 1
#endif

/* the built-in blob: weights/drtty.gresource.xml (gnome.compile_resources) */
extern GResource *skim_drtty_weights_get_resource(void);
#define DRTTY_RES_PATH "/ionospotter/drtty/deeprtty.bin"

#define MAGIC        "DRTTYNN1"
#define VERSION      1u
#define NAME_LEN     48u
#define HEADER_BYTES (8u + 8u + 64u)
#define ENTRY_BYTES  (NAME_LEN + 4u * 2u + 4u * 4u + 4u * 2u)

#define BINS  SKIM_DRTTY_BINS     /* 13 input bins                        */
#define F0    7u                  /* conv 0's output bins (stride 2)      */
#define F1    4u                  /* conv 1's output bins (stride 2)      */
#define C0    24u
#define C1    48u
#define G     8u                  /* both GroupNorms                      */
#define K0    9u                  /* conv 0's taps                        */
#define N0    48u                 /* conv 0's outputs padded to whole GEMM
                                   * blocks: 16 lanes (SSE, plain) and 24
                                   * (drtty_enc_avx2.c) both divide 48     */
#define K1    (C0 * 9u)           /* conv 1's taps: 216                   */
#define N1    48u
#define PE_ROWS 2048u             /* the position code kept for windows up to 30 s */

struct _SkimDrttyNet {
  float       *arena;            /* every float weight, 64-byte aligned slices */
  gsize        arena_n, arena_cap;
  DrttyNet     net;
  float        in_scale[2];      /* the QDQ scales of conv 0's and conv 1's inputs */
  const float *w0;               /* [9][48]: [kt][kf][out], dequantised */
  const float *w1;               /* [216][48]: [cin][kt][kf][out]       */
  const float *zero;             /* [48] zeros: the convs' bias         */
  const float *gn_scale[2], *gn_bias[2], *gamma[2], *beta[2];
  const float *freq;             /* [72]                                */
  float       *pe;               /* [PE_ROWS][144]                      */
  SkimDcw4Isa  isa;
};

/* ---- instruction sets: CW v4's (the same AVX2 library, the same checks) */

static gboolean isa_runs(SkimDcw4Isa isa) {
  SkimDcw4Isa have[3];
  const guint n = skim_dcw4_isas_available(have);
  for (guint i = 0; i < n; i++) {
    if (have[i] == isa) { return TRUE; }
  }
  return FALSE;
}

/* ---- the blob --------------------------------------------------------------- */

static guint32 le32(const guint8 *p) {
  return (guint32)p[0] | (guint32)p[1] << 8 | (guint32)p[2] << 16 | (guint32)p[3] << 24;
}

typedef struct {
  char    name[NAME_LEN + 1];
  guint32 dtype, ndim, dims[4], offset, bytes;
} Entry;

typedef struct {
  SkimDrttyNet *m;
  const guint8 *blob;
  Entry        *entries;
  guint32       count;
  char         *bad;             /* the first failure */
} Bind;

static float *arena_alloc(SkimDrttyNet *m, gsize n) {
  const gsize at = (m->arena_n + 15u) & ~(gsize)15u;
  g_assert(at + n <= m->arena_cap);
  m->arena_n = at + n;
  return m->arena + at;
}

static const Entry *find(Bind *b, const char *name, guint32 dtype, guint ndim, const guint32 *dims) {
  for (guint32 i = 0; i < b->count; i++) {
    const Entry *e = &b->entries[i];
    if (strcmp(e->name, name) != 0) { continue; }
    gboolean ok = e->dtype == dtype && e->ndim == ndim;
    gsize n = 1;
    for (guint d = 0; d < ndim; d++) {
      ok = ok && e->dims[d] == dims[d];
      n *= dims[d];
    }
    ok = ok && e->bytes == n * (dtype == 0 ? 4u : 1u);
    if (!ok) {
      if (!b->bad) { b->bad = g_strdup_printf("tensor %s has another type or shape", name); }
      return NULL;
    }
    return e;
  }
  if (!b->bad) { b->bad = g_strdup_printf("no tensor %s", name); }
  return NULL;
}

#define DIMS(...) (const guint32[]){ __VA_ARGS__ }, \
                  (guint)(sizeof((const guint32[]){ __VA_ARGS__ }) / sizeof(guint32))

static void f32_copy(const guint8 *src, float *dst, gsize n) {
  for (gsize i = 0; i < n; i++) {
    const guint32 u = le32(src + 4 * i);
    memcpy(dst + i, &u, 4);
  }
}

static const float *f32_(Bind *b, const char *name, const guint32 *dims, guint ndim) {
  const Entry *e = find(b, name, 0, ndim, dims);
  if (!e) { return NULL; }
  float *dst = arena_alloc(b->m, e->bytes / 4);
  f32_copy(b->blob + e->offset, dst, e->bytes / 4);
  return dst;
}
#define F32(b, name, ...) f32_((b), (name), DIMS(__VA_ARGS__))

static const gint8 *i8_(Bind *b, const char *name, const guint32 *dims, guint ndim) {
  const Entry *e = find(b, name, 1, ndim, dims);
  return e ? (const gint8 *)(b->blob + e->offset) : NULL;
}
#define I8(b, name, ...) i8_((b), (name), DIMS(__VA_ARGS__))

/* out_proj's weight [144][144] -> [160][144]: each head's 36 rows, then 4
 * zero rows (the attention's padded lanes, always 0, add nothing). */
static const float *out_w_padded(Bind *b, const char *name) {
  const Entry *e = find(b, name, 0, 2, (const guint32[]){ DRTTY_D, DRTTY_D });
  if (!e) { return NULL; }
  float *dst = arena_alloc(b->m, (gsize)DRTTY_ZD * DRTTY_D);
  for (guint h = 0; h < DRTTY_HEADS; h++) {
    for (guint d = 0; d < DRTTY_HEAD_DIM; d++) {
      const guint row = h * DRTTY_HEAD_DIM + d;
      f32_copy(b->blob + e->offset + (gsize)row * DRTTY_D * 4,
               dst + ((gsize)h * DRTTY_HEAD_PAD + d) * DRTTY_D, DRTTY_D);
    }
  }
  return dst;
}

/* pe[t][2i] = sin(t · f_i), pe[t][2i + 1] = cos(t · f_i), the angle in
 * float as the model's Mul computes it. */
static void fill_position_code(const float *freq, guint t0, guint t1, float *pe) {
  for (guint t = t0; t < t1; t++) {
    float *row = pe + (gsize)(t - t0) * DRTTY_D;
    for (guint i = 0; i < DRTTY_D / 2; i++) {
      const float a = (float)t * freq[i];
      row[2 * i] = sinf(a);
      row[2 * i + 1] = cosf(a);
    }
  }
}

static gboolean bind(SkimDrttyNet *m, const guint8 *blob, gsize len, GError **error) {
#define FAIL(...) do { g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, __VA_ARGS__); \
                       g_free(b.entries); g_free(b.bad); return FALSE; } while (0)
  Bind b = { m, blob, NULL, 0, NULL };
  if (len < HEADER_BYTES || memcmp(blob, MAGIC, 8) != 0) {
    FAIL("not a DeepRTTY weights file");
  }
  if (le32(blob + 8) != VERSION) {
    FAIL("DeepRTTY weights version %u, expected %u", le32(blob + 8), VERSION);
  }
  b.count = le32(blob + 12);
  if (memcmp(blob + 16, SKIM_DRTTY_MODEL_SHA256, 64) != 0) {
    FAIL("written from another model file than DeepRTTY's model.onnx 0a77a50d…");
  }
  if (len < HEADER_BYTES + (gsize)b.count * ENTRY_BYTES) { FAIL("truncated"); }
  b.entries = g_new0(Entry, b.count);
  for (guint32 i = 0; i < b.count; i++) {
    const guint8 *p = blob + HEADER_BYTES + (gsize)i * ENTRY_BYTES;
    Entry *e = &b.entries[i];
    memcpy(e->name, p, NAME_LEN);
    e->name[NAME_LEN] = '\0';
    e->dtype = le32(p + NAME_LEN);
    e->ndim = le32(p + NAME_LEN + 4);
    for (int d = 0; d < 4; d++) { e->dims[d] = le32(p + NAME_LEN + 8 + 4 * d); }
    e->offset = le32(p + NAME_LEN + 24);
    e->bytes = le32(p + NAME_LEN + 28);
    if (e->ndim > 4 || (gsize)e->offset + e->bytes > len) { FAIL("tensor out of range"); }
  }

  /* every tensor, its alignment, the dequantised convs, the padded out_proj
   * rows and the padded classifier */
  m->arena_cap = len / 4 + 16 * ((gsize)b.count + 8) + K0 * N0 + K1 * N1 + N1 +
                 (gsize)DRTTY_LAYERS * DRTTY_ZD * DRTTY_D + (DRTTY_D + 1) * DRTTY_CLASSES_PAD;
  m->arena = g_aligned_alloc0(m->arena_cap, sizeof(float), 64);
  m->arena_n = 0;

  /* ---- front end: dequantise the int8 weights as DequantizeLinear does */
  const guint co[2] = { C0, C1 }, ci[2] = { 1, C0 };
  for (guint c = 0; c < 2; c++) {
    char nm[NAME_LEN];
#define P(s) (g_snprintf(nm, sizeof nm, "fe%u.%s", c, (s)), nm)
    const float *sc = F32(&b, P("in_scale"), 1);
    const gint8 *w = I8(&b, P("w"), co[c], ci[c], 3, 3);
    const float *ws = F32(&b, P("w_scale"), co[c]);
    const gint8 *wz = I8(&b, P("w_zp"), co[c]);
    m->gn_scale[c] = F32(&b, P("gn_scale"), G);
    m->gn_bias[c] = F32(&b, P("gn_bias"), G);
    m->gamma[c] = F32(&b, P("gamma"), co[c]);
    m->beta[c] = F32(&b, P("beta"), co[c]);
#undef P
    if (!sc || !w || !ws || !wz || !m->gn_scale[c] || !m->gn_bias[c] || !m->gamma[c] ||
        !m->beta[c]) {
      FAIL("%s", b.bad);
    }
    m->in_scale[c] = sc[0];
    /* im2col weights [in][kt][kf][out]: conv 0 [9][48] (24 outputs padded),
     * conv 1 [24 · 9][48] */
    const gsize N = c == 0 ? N0 : N1;
    float *dq = arena_alloc(m, c == 0 ? (gsize)K0 * N0 : (gsize)K1 * N1);
    for (guint o = 0; o < co[c]; o++) {
      for (guint i = 0; i < ci[c]; i++) {
        for (guint k = 0; k < 9; k++) {
          const int q = w[((gsize)o * ci[c] + i) * 9 + k];
          dq[((gsize)i * 9 + k) * N + o] = (float)(q - (int)wz[o]) * ws[o];
        }
      }
    }
    if (c == 0) { m->w0 = dq; } else { m->w1 = dq; }
  }
  m->zero = arena_alloc(m, N1);

  /* ---- the encoder */
  DrttyNet *n = &m->net;
  n->proj_w = F32(&b, "proj.w", DRTTY_FEAT, DRTTY_D);
  n->proj_b = F32(&b, "proj.b", DRTTY_D);
  n->proj_ng = F32(&b, "proj_norm.g", DRTTY_D);
  n->proj_nb = F32(&b, "proj_norm.b", DRTTY_D);
  m->freq = F32(&b, "pe.freq", DRTTY_D / 2);
  gboolean ok = n->proj_w && n->proj_b && n->proj_ng && n->proj_nb && m->freq;
  for (guint l = 0; l < DRTTY_LAYERS && ok; l++) {
    DrttyLayer *L = &n->layer[l];
    char nm[NAME_LEN];
#define P(s) (g_snprintf(nm, sizeof nm, "l%u.%s", l, (s)), nm)
    L->ffn1_ng = F32(&b, P("ffn1.norm.g"), DRTTY_D);
    L->ffn1_nb = F32(&b, P("ffn1.norm.b"), DRTTY_D);
    L->ffn1_w1 = F32(&b, P("ffn1.w1"), DRTTY_D, DRTTY_FF);
    L->ffn1_b1 = F32(&b, P("ffn1.b1"), DRTTY_FF);
    L->ffn1_w2 = F32(&b, P("ffn1.w2"), DRTTY_FF, DRTTY_D);
    L->ffn1_b2 = F32(&b, P("ffn1.b2"), DRTTY_D);
    L->ffn2_ng = F32(&b, P("ffn2.norm.g"), DRTTY_D);
    L->ffn2_nb = F32(&b, P("ffn2.norm.b"), DRTTY_D);
    L->ffn2_w1 = F32(&b, P("ffn2.w1"), DRTTY_D, DRTTY_FF);
    L->ffn2_b1 = F32(&b, P("ffn2.b1"), DRTTY_FF);
    L->ffn2_w2 = F32(&b, P("ffn2.w2"), DRTTY_FF, DRTTY_D);
    L->ffn2_b2 = F32(&b, P("ffn2.b2"), DRTTY_D);
    L->attn_ng = F32(&b, P("attn_norm.g"), DRTTY_D);
    L->attn_nb = F32(&b, P("attn_norm.b"), DRTTY_D);
    L->qkv_w = F32(&b, P("qkv.w"), DRTTY_D, 3 * DRTTY_D);
    L->qkv_b = F32(&b, P("qkv.b"), 3 * DRTTY_D);
    L->out_w = out_w_padded(&b, P("out.w"));
    L->out_b = F32(&b, P("out.b"), DRTTY_D);
    L->conv_ng = F32(&b, P("conv.norm.g"), DRTTY_D);
    L->conv_nb = F32(&b, P("conv.norm.b"), DRTTY_D);
    L->pwin_w = F32(&b, P("pw_in.w"), DRTTY_D, DRTTY_FF);
    L->pwin_b = F32(&b, P("pw_in.b"), DRTTY_FF);
    L->dw_w = F32(&b, P("dw.w"), DRTTY_DW_KERNEL, DRTTY_D);
    L->dw_b = F32(&b, P("dw.b"), DRTTY_D);
    L->pwout_w = F32(&b, P("pw_out.w"), DRTTY_D, DRTTY_D);
    L->pwout_b = F32(&b, P("pw_out.b"), DRTTY_D);
    L->final_ng = F32(&b, P("final_norm.g"), DRTTY_D);
    L->final_nb = F32(&b, P("final_norm.b"), DRTTY_D);
#undef P
    const float *all[] = { L->ffn1_ng, L->ffn1_nb, L->ffn1_w1, L->ffn1_b1, L->ffn1_w2,
                           L->ffn1_b2, L->attn_ng, L->attn_nb, L->qkv_w, L->qkv_b, L->out_w,
                           L->out_b, L->conv_ng, L->conv_nb, L->pwin_w, L->pwin_b, L->dw_w,
                           L->dw_b, L->pwout_w, L->pwout_b, L->ffn2_ng, L->ffn2_nb,
                           L->ffn2_w1, L->ffn2_b1, L->ffn2_w2, L->ffn2_b2, L->final_ng,
                           L->final_nb };
    for (guint i = 0; i < G_N_ELEMENTS(all); i++) { ok = ok && all[i]; }
  }
  n->out_ng = F32(&b, "out_norm.g", DRTTY_D);
  n->out_nb = F32(&b, "out_norm.b", DRTTY_D);
  const float *cw = F32(&b, "cls.w", DRTTY_D, DRTTY_CLASSES);
  const float *cb = F32(&b, "cls.b", DRTTY_CLASSES);
  if (!ok || !n->out_ng || !n->out_nb || !cw || !cb) { FAIL("%s", b.bad ? b.bad : "?"); }
  /* the classifier padded to 48 columns (zeros) */
  float *pw = arena_alloc(m, (gsize)DRTTY_D * DRTTY_CLASSES_PAD);
  float *pb = arena_alloc(m, DRTTY_CLASSES_PAD);
  for (guint k = 0; k < DRTTY_D; k++) {
    memcpy(pw + (gsize)k * DRTTY_CLASSES_PAD, cw + (gsize)k * DRTTY_CLASSES,
           DRTTY_CLASSES * sizeof(float));
  }
  memcpy(pb, cb, DRTTY_CLASSES * sizeof(float));
  n->cls_w = pw;
  n->cls_b = pb;

  m->pe = g_new0(float, (gsize)PE_ROWS * DRTTY_D);
  fill_position_code(m->freq, 0, PE_ROWS, m->pe);
  g_free(b.entries);
  g_free(b.bad);
  return TRUE;
#undef FAIL
}

void skim_drtty_net_free(SkimDrttyNet *m) {
  if (!m) { return; }
  g_aligned_free(m->arena);
  g_free(m->pe);
  g_free(m);
}

SkimDrttyNet *skim_drtty_net_new(const guint8 *blob, gsize len, gboolean verify, SkimDcw4Isa isa,
                                 GError **error) {
  if (isa != SKIM_DCW4_ISA_AUTO && !isa_runs(isa)) {
    g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                "the %s encoder is not available on this CPU or build", skim_dcw4_isa_name(isa));
    return NULL;
  }
  if (verify) {
    gchar *sha = g_compute_checksum_for_data(G_CHECKSUM_SHA256, blob, len);
    const gboolean same = g_strcmp0(sha, SKIM_DRTTY_BLOB_SHA256) == 0;
    if (!same) {
      g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                  "not DeepRTTY's weights (sha256 %.8s…, expected %.8s…)", sha,
                  SKIM_DRTTY_BLOB_SHA256);
    }
    g_free(sha);
    if (!same) { return NULL; }
  }
  SkimDrttyNet *m = g_new0(SkimDrttyNet, 1);
  if (!bind(m, blob, len, error)) {
    skim_drtty_net_free(m);
    return NULL;
  }
  SkimDcw4Isa have[3];
  skim_dcw4_isas_available(have);
  m->isa = isa == SKIM_DCW4_ISA_AUTO ? have[0] : isa;
  return m;
}

SkimDrttyNet *skim_drtty_net_new_builtin(SkimDcw4Isa isa, GError **error) {
  GBytes *bytes = g_resource_lookup_data(skim_drtty_weights_get_resource(), DRTTY_RES_PATH,
                                         G_RESOURCE_LOOKUP_FLAGS_NONE, error);
  if (!bytes) { return NULL; }
  gsize len = 0;
  const guint8 *p = g_bytes_get_data(bytes, &len);
  SkimDrttyNet *m = skim_drtty_net_new(p, len, TRUE, isa, error);
  g_bytes_unref(bytes);
  return m;
}

const SkimDrttyNet *skim_drtty_net_shared(const char **error) {
  static gsize once = 0;
  static SkimDrttyNet *net = NULL;
  static char *err = NULL;
  if (g_once_init_enter(&once)) {
    SkimDcw4Isa isa = SKIM_DCW4_ISA_AUTO;
    const char *want = g_getenv("SKIM_DRTTY_ISA");
    GError *e = NULL;
    if (want && *want && !skim_dcw4_isa_from_name(want, &isa)) {
      err = g_strdup_printf("SKIM_DRTTY_ISA=%s: not auto, avx2, sse or generic", want);
    } else if (!(net = skim_drtty_net_new_builtin(isa, &e))) {
      err = g_strdup(e->message);
      g_error_free(e);
    }
    g_once_init_leave(&once, 1);
  }
  if (error) { *error = err; }
  return net;
}

SkimDcw4Isa skim_drtty_net_isa(const SkimDrttyNet *m) { return m->isa; }

/* ---- the forward pass ----------------------------------------------------- */

/* The QDQ pair of a uint8 tensor with zero point 0: round half to even,
 * clamp to 0..255, back to float (ONNX QuantizeLinear, DequantizeLinear). */
static inline float qdq_u8(float x, float scale) {
  float q = nearbyintf(x / scale);
  q = q < 0.0f ? 0.0f : (q > 255.0f ? 255.0f : q);
  return q * scale;
}

/* Eigen's vectorised sum as ONNX Runtime's x64 build runs it — CW v4's
 * (dcw4_kernel.c eigen_sum4, where it is explained). */
static float eigen_sum4(const float *v, gsize n, gsize start) {
  enum { P = 4 };
  const gsize s0 = MIN(start, n);
  const gsize aligned = (n - s0) / P * P, aligned2 = (n - s0) / (2 * P) * (2 * P);
  const gsize end = s0 + aligned, end2 = s0 + aligned2;
  if (aligned == 0) {
    float r = v[0];
    for (gsize i = 1; i < n; i++) { r = r + v[i]; }
    return r;
  }
  float p0[P], p1[P];
  for (gsize l = 0; l < P; l++) { p0[l] = v[s0 + l]; }
  if (aligned > P) {
    for (gsize l = 0; l < P; l++) { p1[l] = v[s0 + P + l]; }
    for (gsize i = s0 + 2 * P; i < end2; i += 2 * P) {
      for (gsize l = 0; l < P; l++) {
        p0[l] = p0[l] + v[i + l];
        p1[l] = p1[l] + v[i + P + l];
      }
    }
    for (gsize l = 0; l < P; l++) { p0[l] = p0[l] + p1[l]; }
    if (end > end2) {
      for (gsize l = 0; l < P; l++) { p0[l] = p0[l] + v[end2 + l]; }
    }
  }
  float r = (p0[0] + p0[2]) + (p0[1] + p0[3]);
  for (gsize i = 0; i < s0; i++) { r = r + v[i]; }
  for (gsize i = end; i < n; i++) { r = r + v[i]; }
  return r;
}

/* GroupNorm + ReLU on x planar [C][W] (the model's layout: W = frames ×
 * bins of one channel), G groups of C / G contiguous channels — CW v4's
 * group_norm_relu (dcw4_kernel.c). sq: W · C / G floats. */
static void group_norm_relu(float *x, gsize W, guint C, const float *gs, const float *gb,
                            const float *gamma, const float *beta, float *sq) {
  const gsize n = W * (C / G);
  for (guint g = 0; g < G; g++) {
    float *v = x + g * n;
    const float mean = eigen_sum4(v, n, (4 - (g * n) % 4) % 4) / (float)n;
    for (gsize i = 0; i < n; i++) {
      const float d = v[i] - mean;
      sq[i] = d * d;
    }
    const float inv = 1.0f / sqrtf(eigen_sum4(sq, n, 0) / (float)n + 1e-5f);
    const float cs = inv * gs[g];
    const float sh = gb[g] - mean * cs;
    for (guint c = g * (C / G); c < (g + 1) * (C / G); c++) {
      float *row = x + (gsize)c * W;
      for (gsize i = 0; i < W; i++) {
        float y = row[i] * cs + sh;
        y = y * gamma[c] + beta[c];
        row[i] = y > 0.0f ? y : 0.0f;
      }
    }
  }
}

/* A thread's scratch: grown on demand, freed when the thread ends. */
typedef struct {
  float *xq, *col, *mm, *planar, *sq, *c0, *feat, *pe, *work, *logits;
  gsize  n_xq, n_col, n_mm, n_planar, n_sq, n_c0, n_feat, n_pe, n_work, n_logits;
} Scratch;

static void scratch_free(gpointer p) {
  Scratch *s = p;
  g_free(s->xq); g_free(s->col); g_free(s->mm); g_free(s->planar); g_free(s->sq);
  g_free(s->c0); g_free(s->feat); g_free(s->pe); g_free(s->work); g_free(s->logits);
  g_free(s);
}

static GPrivate scratch_key = G_PRIVATE_INIT(scratch_free);

static float *grow(float **buf, gsize *have, gsize n) {
  if (n > *have) {
    *buf = g_renew(float, *buf, n);
    *have = n;
  }
  return *buf;
}

static void zero(float *p, gsize n) { memset(p, 0, n * sizeof(float)); }

/* tile [T][13] -> feat [T1][48 · 4] (c · 4 + f, the model's permute + view):
 * QDQ, conv 3×3 stride (2, 2) pad 1 (13 → 7 bins), GroupNorm 8, ReLU, QDQ,
 * conv 3×3 stride (1, 2) pad 1 (7 → 4 bins), GroupNorm 8, ReLU. */
static void front_end(const SkimDrttyNet *m, const float *tile, guint T, float *feat, Scratch *s,
                      SkimDcw4Isa isa) {
  const DrttyMatmulFn matmul = isa == SKIM_DCW4_ISA_AVX2 ? drtty_matmul_avx2
                             : isa == SKIM_DCW4_ISA_SSE  ? drtty_matmul_sse
                                                         : drtty_matmul_generic;
  const guint T1 = skim_drtty_output_frames(T);
  const gsize R0 = (gsize)T1 * F0;         /* conv 0's outputs: frames × 7 bins */
  const gsize R1 = (gsize)T1 * F1;         /* conv 1's outputs: frames × 4 bins */
  float *xq = grow(&s->xq, &s->n_xq, (gsize)T * BINS);
  for (gsize i = 0; i < (gsize)T * BINS; i++) { xq[i] = qdq_u8(tile[i], m->in_scale[0]); }
  /* conv 0: col [T1 · 7][9] x w0 [9][48] */
  float *col = grow(&s->col, &s->n_col, MAX(R0 * K0, R1 * K1));
  zero(col, R0 * K0);
  for (guint t = 0; t < T1; t++) {
    for (guint fo = 0; fo < F0; fo++) {
      float *row = col + ((gsize)t * F0 + fo) * K0;
      for (guint dt = 0; dt < 3; dt++) {
        const int ti = (int)(2 * t + dt) - 1;
        if (ti < 0 || ti >= (int)T) { continue; }
        for (guint df = 0; df < 3; df++) {
          const int fi = (int)(2 * fo + df) - 1;
          if (fi >= 0 && fi < (int)BINS) { row[dt * 3 + df] = xq[(gsize)ti * BINS + fi]; }
        }
      }
    }
  }
  float *mm = grow(&s->mm, &s->n_mm, MAX(R0 * N0, R1 * N1));
  matmul(col, (unsigned)R0, K0, m->w0, N0, m->zero, mm);
  /* planar [24][T1 · 7], GroupNorm, ReLU, QDQ, back to c0 [T1 · 7][24] */
  float *planar = grow(&s->planar, &s->n_planar, MAX(R0 * C0, R1 * C1));
  for (gsize r = 0; r < R0; r++) {
    for (guint c = 0; c < C0; c++) { planar[c * R0 + r] = mm[r * N0 + c]; }
  }
  float *sq = grow(&s->sq, &s->n_sq, MAX(R0 * (C0 / G), R1 * (C1 / G)));
  group_norm_relu(planar, R0, C0, m->gn_scale[0], m->gn_bias[0], m->gamma[0], m->beta[0], sq);
  float *c0 = grow(&s->c0, &s->n_c0, R0 * C0);
  for (gsize r = 0; r < R0; r++) {
    for (guint c = 0; c < C0; c++) { c0[r * C0 + c] = qdq_u8(planar[c * R0 + r], m->in_scale[1]); }
  }
  /* conv 1: col [T1 · 4][24 · 3 · 3] x w1 [216][48] */
  zero(col, R1 * K1);
  for (guint t = 0; t < T1; t++) {
    for (guint fo = 0; fo < F1; fo++) {
      float *row = col + ((gsize)t * F1 + fo) * K1;
      for (guint dt = 0; dt < 3; dt++) {
        const int ti = (int)(t + dt) - 1;
        if (ti < 0 || ti >= (int)T1) { continue; }
        for (guint df = 0; df < 3; df++) {
          const int fi = (int)(2 * fo + df) - 1;
          if (fi < 0 || fi >= (int)F0) { continue; }
          const float *src = c0 + ((gsize)ti * F0 + fi) * C0;
          for (guint c = 0; c < C0; c++) { row[c * 9 + dt * 3 + df] = src[c]; }
        }
      }
    }
  }
  matmul(col, (unsigned)R1, K1, m->w1, N1, m->zero, mm);
  for (gsize r = 0; r < R1; r++) {
    for (guint c = 0; c < C1; c++) { planar[(gsize)c * R1 + r] = mm[r * N1 + c]; }
  }
  group_norm_relu(planar, R1, C1, m->gn_scale[1], m->gn_bias[1], m->gamma[1], m->beta[1], sq);
  for (guint t = 0; t < T1; t++) {
    for (guint c = 0; c < C1; c++) {
      for (guint f = 0; f < F1; f++) {
        feat[(gsize)t * DRTTY_FEAT + c * F1 + f] = planar[(gsize)c * R1 + (gsize)t * F1 + f];
      }
    }
  }
}

void skim_drtty_net_run(const SkimDrttyNet *m, const float *tile, guint T, float *logp,
                        SkimDcw4Isa force) {
  if (T == 0) { return; }
#if defined(DRTTY_X86)
  /* denormals flushed for the run (FTZ, DAZ), the caller's mode restored */
  const unsigned csr = _mm_getcsr();
  _mm_setcsr(csr | 0x8040u);
#endif
  Scratch *s = g_private_get(&scratch_key);
  if (!s) {
    s = g_new0(Scratch, 1);
    g_private_set(&scratch_key, s);
  }
  const SkimDcw4Isa isa = force != SKIM_DCW4_ISA_AUTO && isa_runs(force) ? force : m->isa;
  const guint T1 = skim_drtty_output_frames(T);
  float *feat = grow(&s->feat, &s->n_feat, (gsize)T1 * DRTTY_FEAT);
  front_end(m, tile, T, feat, s, isa);
  const float *pe = m->pe;
  if (T1 > PE_ROWS) {
    float *tmp = grow(&s->pe, &s->n_pe, (gsize)T1 * DRTTY_D);
    fill_position_code(m->freq, 0, T1, tmp);
    pe = tmp;
  }
  float *work = grow(&s->work, &s->n_work, drtty_work_floats(T1));
  float *logits = grow(&s->logits, &s->n_logits, (gsize)T1 * DRTTY_CLASSES_PAD);
  const DrttyEncodeFn encode = isa == SKIM_DCW4_ISA_AVX2 ? drtty_encode_avx2
                             : isa == SKIM_DCW4_ISA_SSE  ? drtty_encode_sse
                                                         : drtty_encode_generic;
  encode(&m->net, feat, pe, T1, logits, work);
  /* LogSoftmax over the 33 classes */
  for (guint t = 0; t < T1; t++) {
    const float *z = logits + (gsize)t * DRTTY_CLASSES_PAD;
    float *o = logp + (gsize)t * DRTTY_CLASSES;
    float mx = z[0];
    for (guint k = 1; k < DRTTY_CLASSES; k++) { mx = MAX(mx, z[k]); }
    float sum = 0.0f;
    for (guint k = 0; k < DRTTY_CLASSES; k++) { sum += expf(z[k] - mx); }
    const float ls = logf(sum);
    for (guint k = 0; k < DRTTY_CLASSES; k++) { o[k] = z[k] - mx - ls; }
  }
#if defined(DRTTY_X86)
  _mm_setcsr(csr);
#endif
}

/* ---- the input normalisation (e04's rtty_stream.py audio_to_spectrogram) */

static int cmp_float(const void *a, const void *b) {
  const float x = *(const float *)a, y = *(const float *)b;
  return (x > y) - (x < y);
}

/* the element of rank k (0-based, ascending) of v[n]; v is reordered */
static float select_rank(float *v, gsize n, gsize k) {
  qsort(v, n, sizeof(float), cmp_float);
  return v[k];
}

void skim_drtty_normalize(float *x, guint T) {
  if (T == 0) { return; }
  const gsize n = (gsize)T * BINS;
  /* each frame's level: its bin of rank floor(0.25 · 12) = 3 */
  float *lv = g_new(float, T), *tmp = g_new(float, MAX(n, (gsize)BINS));
  float peak = x[0];
  for (guint t = 0; t < T; t++) {
    memcpy(tmp, x + (gsize)t * BINS, BINS * sizeof(float));
    lv[t] = select_rank(tmp, BINS, (gsize)floor(0.25 * (BINS - 1)));
    for (guint b = 0; b < BINS; b++) { peak = MAX(peak, x[(gsize)t * BINS + b]); }
  }
  /* the reference: the levels' rank floor(0.9 · (T − 1)); active frames at
   * least 1 % of it (both in float, as NumPy's float32 arrays) */
  memcpy(tmp, lv, T * sizeof(float));
  const float ref = select_rank(tmp, T, (gsize)floor(0.9 * (double)(T - 1)));
  const float thr = ref * 0.01f;
  gsize na = 0;
  for (guint t = 0; t < T; t++) {
    if (lv[t] >= thr) {
      memcpy(tmp + na, x + (gsize)t * BINS, BINS * sizeof(float));
      na += BINS;
    }
  }
  const double q = select_rank(tmp, na, (gsize)floor(0.25 * (double)(na - 1)));
  const double noise = MAX(MAX(q / 0.7585276164409321, (double)peak * 0.001), 1e-5);
  const float nf = (float)noise;
  for (gsize i = 0; i < n; i++) { x[i] = log1pf(x[i] / nf); }
  g_free(lv);
  g_free(tmp);
}
