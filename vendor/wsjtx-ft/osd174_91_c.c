/* osd174_91 in C — OURS (see VENDOR.md), in place of ft8/osd174_91.f90, which
 * stays in the tree unpatched and is not compiled into the decoder: WSJT-X's
 * ordered-statistics decoder for the (174,91) code with its helpers
 * (mrbencode91, nextpat91, boxit91, fetchit91), the same algorithm step for
 * step, on bit-packed words instead of integer*1 arrays. decode174_91.f90
 * calls it exactly as upstream's (the symbol osd174_91_, arguments by
 * reference). Dan, 2026-12-05: "navrhy na zmeny v workflow dekodovani,
 * pripadne prekladu do C" — the OSD was 70–80 % of an FT8 cycle's CPU; this
 * one is 11 times faster a call, the decoder's CPU 76 % at depth 2 and 57 %
 * at depth 3 (the eight recorded pairs), and its output is upstream's byte
 * for byte (572 FT8 and 207 FT4 runs; the gate osd-c compares the two
 * routines on the same inputs).
 *
 * Bit-identical by construction:
 *  - GF(2) work (the Gaussian elimination, encoding, the error patterns) is
 *    exact in any representation; the order of the pivots, of the column
 *    swaps and of the test patterns is upstream's. The rows stay in the
 *    code's own column order: upstream's reordered column i is column
 *    indices[i] here, a column swap is a swap in indices[].
 *  - the sort is upstream's own indexx (called, not rewritten);
 *  - every floating-point sum runs in upstream's order: a sum over
 *    bit(i) * absrx(i) for i ascending equals the sum of absrx(i) over the
 *    set bits ascending, as long as every absrx is finite (x + 0.0 == x).
 *    With an Inf or a NaN among the LLRs (0 * Inf is NaN) the sums are taken
 *    in full, the long way. So: never -ffast-math on this file.
 *  - the saved state is upstream's: the generator matrix is built at the
 *    first call for that call's k and kept ("first"); fetchit91's lastpat
 *    and inext live across calls. Not thread-safe, as upstream is not.
 *
 * Where upstream is undefined this is not the same: ndeep 6 with k > 79
 * reads e2sub(1:95) beyond its N-k elements (here: the N-k there are); a
 * later call with a larger k than the first reads beyond gen (here: rows
 * built by the first call's rule). Neither happens in FT8/FT4: k is 91 and
 * ndeep 2.
 *
 * Derived from WSJT-X's lib/ft8/osd174_91.f90 (GPL-3, see COPYING).
 * Copyright (C) 2026 ionospotter authors. GPL-3.0-or-later.
 */
#include <math.h>
#include <stdint.h>
#include <string.h>

#define N 174
#define KMAX 91
#define NPAIR 5000
#define FPMAX (1 << 17)                /* ntau is 17 at most                 */

typedef struct { uint64_t w[3]; } Row; /* bit c of the 174: column c+1       */

extern void indexx_(float *arr, int *n, int *indx);
extern void get_crc14_(int8_t *mc, int *len, int *ncrc);
extern void encode174_91_nocrc_(int8_t *message, int8_t *codeword);

static inline int pop64(uint64_t x) {
#if defined(__POPCNT__) || defined(__aarch64__)
  return __builtin_popcountll(x);
#else
  x = x - ((x >> 1) & 0x5555555555555555ull);
  x = (x & 0x3333333333333333ull) + ((x >> 2) & 0x3333333333333333ull);
  x = (x + (x >> 4)) & 0x0f0f0f0f0f0f0f0full;
  return (int)((x * 0x0101010101010101ull) >> 56);
#endif
}
static inline int rbit(const Row *r, int i) { return (int)((r->w[i >> 6] >> (i & 63)) & 1u); }
static inline void rxor(Row *a, const Row *b) { a->w[0] ^= b->w[0]; a->w[1] ^= b->w[1]; a->w[2] ^= b->w[2]; }
static inline int rpop(const Row *a, const Row *b) {
  return pop64(a->w[0] ^ b->w[0]) + pop64(a->w[1] ^ b->w[1]) + pop64(a->w[2] ^ b->w[2]);
}
static inline int pbit(const uint64_t *w, int i) { return (int)((w[i >> 6] >> (i & 63)) & 1u); }

/* s + the sum of v[i] over the set bits of w[0..nw), i ascending */
static inline float acc_set(float s, const uint64_t *w, int nw, const float *v) {
  for (int j = 0; j < nw; j++) {
    uint64_t x = w[j];
    const float *vj = v + 64 * j;
    while (x) { s += vj[__builtin_ctzll(x)]; x &= x - 1; }
  }
  return s;
}
/* the same the long way: bit * v for every i < n (an Inf or NaN in v) */
static float acc_full(float s, const uint64_t *w, int n, const float *v) {
  for (int i = 0; i < n; i++) { s += (float)((w[i >> 6] >> (i & 63)) & 1u) * v[i]; }
  return s;
}

/* upstream's get_crc14 on a whole message: 0 when its CRC is consistent */
static int crc14(const int8_t *mc, int len) {
  static const int8_t p[15] = { 1, 1, 0, 0, 1, 1, 1, 0, 1, 0, 1, 0, 1, 1, 1 };   /* 0x6757 */
  int8_t r[15];
  memcpy(r, mc, 15);
  for (int i = 0; i <= len - 15; i++) {
    r[14] = mc[i + 14];
    const int8_t r1 = r[0];
    for (int j = 0; j < 14; j++) { r[j] = (int8_t)((r[j + 1] + r1 * p[j + 1]) & 1); }   /* mod 2, then cshift */
    r[14] = (int8_t)((r1 + r1 * p[0]) & 1);
  }
  int ncrc = 0;
  for (int j = 0; j < 14; j++) { ncrc = (ncrc << 1) | r[j]; }
  return ncrc;
}

/* The next test error pattern: upstream's nextpat91 on the k bits of mi.
 * Returns the new iflag (the lowest 1, counted from 1), -1 after the last. */
static inline int nextpat(uint64_t *mi, int k, int iorder) {
  /* ind: the last i with mi(i) = 0 and mi(i+1) = 1 */
  const uint64_t t0 = ~mi[0] & ((mi[0] >> 1) | (mi[1] << 63)), t1 = ~mi[1] & (mi[1] >> 1);
  if (!(t0 | t1)) { return -1; }               /* no more patterns of this order */
  const int ind = t1 ? 127 - __builtin_clzll(t1) : 63 - __builtin_clzll(t0);   /* from 0 */
  uint64_t ms[2];
  if (ind < 64) {
    ms[0] = (mi[0] & ((1ull << ind) - 1)) | (1ull << ind);
    ms[1] = 0;
  } else {
    ms[0] = mi[0];
    ms[1] = (mi[1] & ((1ull << (ind - 64)) - 1)) | (1ull << (ind - 64));
  }
  if (ind + 2 < k) {
    const int nz = iorder - pop64(ms[0]) - pop64(ms[1]);
    for (int i = k - nz; i < k; i++) { ms[i >> 6] |= 1ull << (i & 63); }
  }
  mi[0] = ms[0];
  mi[1] = ms[1];
  return 1 + (ms[0] ? __builtin_ctzll(ms[0]) : 64 + __builtin_ctzll(ms[1]));
}
static inline void pat_top(uint64_t *mi, int k, int n) {     /* mi(k-n+1:k) = 1, the rest 0 */
  mi[0] = mi[1] = 0;
  for (int i = k - n; i < k; i++) { mi[i >> 6] |= 1ull << (i & 63); }
}

/* ---- the saved state ------------------------------------------------------ */
static int gen_have;                           /* upstream's "first"           */
static Row gen_row[KMAX];                      /* gen(i, 1:N)                  */
/* boxit91 / fetchit91 (upstream's common /boxes/ and fetchit91's SAVE) */
static int box_fp[FPMAX], box_np[NPAIR + 1], box_i1[NPAIR + 1], box_i2[NPAIR + 1], box_tail[FPMAX];
static int fetch_lastpat, fetch_inext;

static void gen_fill(int k, int8_t *message91, int8_t *cw) {
  memset(gen_row, 0, sizeof(gen_row));
  for (int i = 1; i <= KMAX; i++) {
    memset(message91, 0, KMAX);
    message91[i - 1] = 1;
    if (i <= 77) {
      int8_t m96[96];
      int len = 96, ncrc14 = 0;
      memset(m96, 0, sizeof(m96));
      memcpy(m96, message91, KMAX);
      get_crc14_(m96, &len, &ncrc14);
      for (int j = 0; j < 14; j++) { message91[77 + j] = (int8_t)((ncrc14 >> (13 - j)) & 1); }
      for (int j = 78; j <= k; j++) { message91[j - 1] = 0; }
    }
    encode174_91_nocrc_(message91, cw);
    for (int c = 0; c < N; c++) {
      if (cw[c] == 1) { gen_row[i - 1].w[c >> 6] |= 1ull << (c & 63); }
    }
  }
}

void osd174_91_(float *llr, int *kp, int8_t *apmask, int *ndeep, int8_t *message91, int8_t *cw,
                int *nhardmin, float *dmin_out) {
  const int k = *kp, np = N - k;               /* np: the parity bits          */
  float absrx[N], absl[N + 64];
  int indx[N], indices[N];
  Row g[KMAX], hd, c0, cwbest;
  uint64_t par[KMAX][2], apm[2] = { 0, 0 }, m0[2] = { 0, 0 }, misub[2];

  if (!gen_have) { gen_fill(k, message91, cw); gen_have = 1; }

  /* hard decisions and the reliabilities, sorted (ascending) */
  int finite = 1;
  memset(&hd, 0, sizeof(hd));
  for (int i = 0; i < N; i++) {
    if (llr[i] >= 0.0f) { hd.w[i >> 6] |= 1ull << (i & 63); }
    absrx[i] = fabsf(llr[i]);
    if (!isfinite(absrx[i])) { finite = 0; }
  }
  { int n = N; indexx_(absrx, &n, indx); }

  /* the columns in order of decreasing reliability: upstream's column i+1
   * is column indices[i] of g */
  for (int i = 0; i < N; i++) { indices[i] = indx[N - 1 - i] - 1; }
  memcpy(g, gen_row, sizeof(Row) * (size_t)k);

  /* Gaussian elimination: the most reliable bits in positions 1:k */
  for (int id = 0; id < k; id++) {
    const Row piv = g[id];
    const int last = k + 20 < N ? k + 20 : N;  /* "The 20 is ad hoc - beware"  */
    for (int icol = id; icol < last; icol++) {
      const int c = indices[icol];
      if (!rbit(&piv, c)) { continue; }
      if (icol != id) { indices[icol] = indices[id]; indices[id] = c; }   /* reorder the columns */
      const int wa = c >> 6, sa = c & 63;
      for (int ii = 0; ii < k; ii++) {
        const uint64_t m = 0 - ((g[ii].w[wa] >> sa) & 1ull);
        g[ii].w[0] ^= piv.w[0] & m;
        g[ii].w[1] ^= piv.w[1] & m;
        g[ii].w[2] ^= piv.w[2] & m;
      }
      g[id] = piv;                             /* (it cancelled itself)        */
      break;
    }
  }

  /* in the new order: the reliabilities, m0 = the k hard decisions, the mask */
  memset(absl + N, 0, 64 * sizeof(float));
  for (int i = 0; i < N; i++) { absl[i] = absrx[indices[i]]; }
  for (int i = 0; i < k; i++) {
    const int c = indices[i];
    m0[i >> 6] |= (uint64_t)rbit(&hd, c) << (i & 63);
    apm[i >> 6] |= (uint64_t)(apmask[c] & 1) << (i & 63);
  }
  const int any_apm = (apm[0] | apm[1]) != 0;
  const float *absp = absl + k;                /* absrx(k+1:N)                 */

  /* each row's parity part, the bits k+1..N of the new order, from bit 0 on */
  uint8_t pw[N], ps[N];
  for (int j = 0; j < np; j++) { pw[j] = (uint8_t)(indices[k + j] >> 6); ps[j] = (uint8_t)(indices[k + j] & 63); }
#define PARITY(dst, r) do { \
    uint64_t a_ = 0, b_ = 0; \
    const int n0_ = np < 64 ? np : 64; \
    for (int j_ = 0; j_ < n0_; j_++) { a_ |= (((r).w[pw[j_]] >> ps[j_]) & 1ull) << j_; } \
    for (int j_ = 64; j_ < np; j_++) { b_ |= (((r).w[pw[j_]] >> ps[j_]) & 1ull) << (j_ - 64); } \
    (dst)[0] = a_; (dst)[1] = b_; \
  } while (0)
  /* the first k bits of the new order (rarely needed: the rows are unit vectors there) */
#define MESSAGE(dst, r) do { \
    (dst)[0] = (dst)[1] = 0; \
    for (int i_ = 0; i_ < k; i_++) { (dst)[i_ >> 6] |= (uint64_t)rbit(&(r), indices[i_]) << (i_ & 63); } \
  } while (0)
  for (int i = 0; i < k; i++) { PARITY(par[i], g[i]); }

  /* the order-0 codeword c0 = encode(m0), and e0 = its parity part ^ hdec's */
  uint64_t ec0[2];
  PARITY(ec0, hd);
  memset(&c0, 0, sizeof(c0));
  for (int j = 0; j < 2; j++) {
    uint64_t x = m0[j];
    while (x) {
      const int i = 64 * j + __builtin_ctzll(x);
      x &= x - 1;
      rxor(&c0, &g[i]);
      ec0[0] ^= par[i][0];
      ec0[1] ^= par[i][1];
    }
  }
  int nhard = rpop(&c0, &hd);
  float dmin;
  {
    const Row nx = { { c0.w[0] ^ hd.w[0], c0.w[1] ^ hd.w[1], c0.w[2] ^ hd.w[2] } };
    uint64_t nm[2];
    MESSAGE(nm, nx);
    dmin = finite ? acc_set(acc_set(0.0f, nm, 2, absl), ec0, 2, absp)
                  : acc_full(acc_full(0.0f, nm, k, absl), ec0, np, absp);
  }
  cwbest = c0;

  int nord = 0, npre1 = 0, npre2 = 0, nt = 0, ntheta = 0, ntau = 0;
  uint64_t ntm0, ntm1;                         /* e2(1:nt), as masks          */
  if (*ndeep == 0) { goto done; }
  if (*ndeep > 6) { *ndeep = 6; }
  if (*ndeep == 1) {        nord = 1; npre1 = 0; npre2 = 0; nt = 40; ntheta = 12;
  } else if (*ndeep == 2) { nord = 1; npre1 = 1; npre2 = 0; nt = 40; ntheta = 10;
  } else if (*ndeep == 3) { nord = 1; npre1 = 1; npre2 = 1; nt = 40; ntheta = 12; ntau = 14;
  } else if (*ndeep == 4) { nord = 2; npre1 = 1; npre2 = 1; nt = 40; ntheta = 12; ntau = 17;
  } else if (*ndeep == 5) { nord = 3; npre1 = 1; npre2 = 1; nt = 40; ntheta = 12; ntau = 15;
  } else {                  nord = 4; npre1 = 1; npre2 = 1; nt = 95; ntheta = 12; ntau = 15;
  }
  if (nt > np) { nt = np; }                    /* upstream reads beyond e2sub  */
  ntm0 = nt >= 64 ? ~0ull : (1ull << nt) - 1;
  ntm1 = nt > 64 ? (nt >= 128 ? ~0ull : (1ull << (nt - 64)) - 1) : 0;

  for (int iorder = 1; iorder <= nord; iorder++) {
    pat_top(misub, k, iorder);
    int iflag = k - iorder + 1;
    while (iflag >= 0) {
      const int iend = (iorder == nord && npre1 == 0) ? iflag : 1;
      if (any_apm && ((apm[0] & misub[0]) | (apm[1] & misub[1]))) {
        iflag = nextpat(misub, k, iorder);     /* every n1 of it is skipped    */
        continue;
      }
      /* n1 = iflag: the pattern itself (mi = misub) */
      Row cb = c0;                             /* encode(m0 ^ misub)           */
      uint64_t e0 = ec0[0], e1 = ec0[1];       /* e2sub                        */
      for (int j = 0; j < 2; j++) {
        uint64_t x = misub[j];
        while (x) {
          const int i = 64 * j + __builtin_ctzll(x);
          x &= x - 1;
          rxor(&cb, &g[i]);
          e0 ^= par[i][0];
          e1 ^= par[i][1];
        }
      }
      /* d1 = sum(ieor(me(1:k), hdec(1:k)) * absrx(1:k)), and that is misub */
      const float d1 = finite ? acc_set(0.0f, misub, 2, absl) : acc_full(0.0f, misub, k, absl);
      if (pop64(e0 & ntm0) + (ntm1 ? pop64(e1 & ntm1) : 0) + 1 <= ntheta) {
        const uint64_t e[2] = { e0, e1 };
        const float dd = d1 + (finite ? acc_set(0.0f, e, 2, absp) : acc_full(0.0f, e, np, absp));
        if (dd < dmin) { dmin = dd; cwbest = cb; nhard = rpop(&cb, &hd); }
      }
      /* n1 below iflag: one more bit */
      const int lim = ntheta - 2;
      for (int b = iflag - 2; b >= iend - 1; b--) {
        if (any_apm && pbit(apm, b)) { continue; }
        const uint64_t x0 = e0 ^ par[b][0];
        if (ntm1) {
          if (pop64(x0 & ntm0) + pop64((e1 ^ par[b][1]) & ntm1) > lim) { continue; }
        } else if (pop64(x0 & ntm0) > lim) {
          continue;
        }
        const uint64_t e[2] = { x0, e1 ^ par[b][1] };
        Row ce = cb;
        rxor(&ce, &g[b]);
        const int nb = rbit(&ce, indices[b]) ^ rbit(&hd, indices[b]);   /* ieor(ce(n1), hdec(n1)) */
        float dd;
        if (finite) {
          dd = (d1 + (nb ? absl[b] : 0.0f)) + acc_set(0.0f, e, 2, absp);
        } else {
          dd = (d1 + (float)nb * absl[b]) + acc_full(0.0f, e, np, absp);
        }
        if (dd < dmin) { dmin = dd; cwbest = ce; nhard = rpop(&ce, &hd); }
      }
      iflag = nextpat(misub, k, iorder);
    }
  }

  if (npre2 == 1) {
    /* the patterns' first ntau parity bits as upstream's ipat (element 1 the
     * top bit): linear, so a pair's is the XOR of its rows' */
    int rev[KMAX];
    for (int i = 0; i < k; i++) {
      int v = 0;
      for (int j = 0; j < ntau; j++) { if (pbit(par[i], j)) { v |= 1 << (ntau - 1 - j); } }
      rev[i] = v;
    }
    /* boxit91, reset: fp = -1 (only the 2^ntau entries an ipat can reach) */
    memset(box_fp, 0xff, sizeof(int) << ntau);
    int ntotal = 0;
    for (int i1 = k; i1 >= 1; i1--) {
      for (int i2 = i1 - 1; i2 >= 1; i2--) {
        ntotal++;
        if (ntotal > NPAIR) { continue; }      /* upstream's arrays end there  */
        const int ipat = rev[i1 - 1] ^ rev[i2 - 1];
        box_i1[ntotal] = i1;
        box_i2[ntotal] = i2;
        box_np[ntotal] = -1;
        if (box_fp[ipat] == -1) {
          box_fp[ipat] = ntotal;
        } else {
          box_np[box_tail[ipat]] = ntotal;     /* the end of its chain         */
        }
        box_tail[ipat] = ntotal;
      }
    }

    /* the second pre-processing rule */
    fetch_lastpat = -1;                        /* fetchit91, reset             */
    pat_top(misub, k, nord);
    int iflag = k - nord + 1;
    while (iflag >= 0) {
      Row cb = c0;
      uint64_t e0 = ec0[0], e1 = ec0[1];
      for (int j = 0; j < 2; j++) {
        uint64_t x = misub[j];
        while (x) {
          const int i = 64 * j + __builtin_ctzll(x);
          x &= x - 1;
          rxor(&cb, &g[i]);
          e0 ^= par[i][0];
          e1 ^= par[i][1];
        }
      }
      const int mis_apm = any_apm && ((apm[0] & misub[0]) | (apm[1] & misub[1]));
      int base = 0;
      for (int j = 0; j < ntau; j++) {
        if (((j < 64 ? e0 >> j : e1 >> (j - 64)) & 1u)) { base |= 1 << (ntau - 1 - j); }
      }
      for (int i2 = 0; i2 <= ntau; i2++) {
        const int ipat = base ^ (i2 > 0 ? 1 << (ntau - i2) : 0);
        for (;;) {
          /* fetchit91 */
          int in1, in2;
          const int index = box_fp[ipat];
          if (fetch_lastpat != ipat && index > 0) {
            in1 = box_i1[index]; in2 = box_i2[index]; fetch_inext = box_np[index];
          } else if (fetch_lastpat == ipat && fetch_inext > 0) {
            in1 = box_i1[fetch_inext]; in2 = box_i2[fetch_inext]; fetch_inext = box_np[fetch_inext];
          } else {
            in1 = -1; in2 = -1; fetch_inext = -1;
          }
          fetch_lastpat = ipat;
          if (!(in1 > 0 && in2 > 0)) { break; }
          const int a = in1 - 1, b = in2 - 1;
          const int has_a = pbit(misub, a), has_b = pbit(misub, b);
          const int weight = nord + !has_a + !has_b;           /* sum(mi)      */
          if (weight < nord + npre1 + npre2 || mis_apm || (any_apm && (pbit(apm, a) | pbit(apm, b)))) {
            break;                             /* upstream's "cycle": the next i2 */
          }
          Row ce = cb;
          uint64_t e[2] = { e0, e1 };
          if (!has_a) { rxor(&ce, &g[a]); e[0] ^= par[a][0]; e[1] ^= par[a][1]; }
          if (!has_b) { rxor(&ce, &g[b]); e[0] ^= par[b][0]; e[1] ^= par[b][1]; }
          const Row nx = { { ce.w[0] ^ hd.w[0], ce.w[1] ^ hd.w[1], ce.w[2] ^ hd.w[2] } };
          uint64_t nm[2];
          MESSAGE(nm, nx);
          const float dd = finite ? acc_set(acc_set(0.0f, nm, 2, absl), e, 2, absp)
                                  : acc_full(acc_full(0.0f, nm, k, absl), e, np, absp);
          if (dd < dmin) { dmin = dd; cwbest = ce; nhard = pop64(nx.w[0]) + pop64(nx.w[1]) + pop64(nx.w[2]); }
        }
      }
      iflag = nextpat(misub, k, nord);
    }
  }

done:
  /* [message bits][parity bits]: the rows never left that order */
  for (int c = 0; c < N; c++) { cw[c] = (int8_t)rbit(&cwbest, c); }
  memcpy(message91, cw, KMAX);
  {
    int8_t m96[96];
    memset(m96, 0, sizeof(m96));
    memcpy(m96, cw, 77);
    memcpy(m96 + 82, cw + 77, 14);
    if (crc14(m96, 96) != 0) { nhard = -nhard; }
  }
  *nhardmin = nhard;
  *dmin_out = dmin;
}
