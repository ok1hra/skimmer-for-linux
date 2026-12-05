/* The gate osd-c: WSJT-X's own osd174_91 (ft8/osd174_91.f90, compiled here
 * unpatched) against ours in C (osd174_91_c.c, compiled here as
 * osd174_91_c_), on the same inputs — message91, cw, nhardmin and dmin must
 * come out bit for bit the same, and the arguments be left the same.
 * Inputs: noisy codewords at five noise levels, pure noise, ties and zeros,
 * three magnitudes, five shapes of the AP mask, an Inf or a NaN now and then.
 *
 *   ionospotter-osd-test K       one k a process: the routine keeps the
 *                                generator matrix of its first call's k
 *
 * FT8 and FT4 call it with k = 91 and ndeep = 2; the other orders and k = 77
 * are run so that a later change of ft8b's choice is still covered.
 * Copyright (C) 2026 ionospotter authors. GPL-3.0-or-later. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define N 174
void osd174_91_(float *, int *, int8_t *, int *, int8_t *, int8_t *, int *, float *);     /* upstream's, Fortran */
void osd174_91_c_(float *, int *, int8_t *, int *, int8_t *, int8_t *, int *, float *);   /* ours             */
void get_crc14_(int8_t *, int *, int *);
void encode174_91_nocrc_(int8_t *, int8_t *);
static uint64_t s;
static uint64_t rnd(void) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
static double uni(void) { return (double)(rnd() >> 11) / 9007199254740992.0; }
static double gauss(void) { double u = uni(), v = uni(); if (u < 1e-300) { u = 1e-300; } return sqrt(-2 * log(u)) * cos(6.283185307179586 * v); }

static void make(int kind, float *llr, int8_t *apmask) {
  int8_t msg[91], cw[N], m96[96];
  int len = 96, crc = 0;
  for (int i = 0; i < 77; i++) { msg[i] = rnd() & 1; }
  memset(m96, 0, 96); memcpy(m96, msg, 77);
  get_crc14_(m96, &len, &crc);
  for (int j = 0; j < 14; j++) { msg[77 + j] = (crc >> (13 - j)) & 1; }
  encode174_91_nocrc_(msg, cw);
  const int what = kind % 8;
  /* sigma: from "BP nearly decodes" to "hopeless" */
  const double sig = what == 0 ? 0.55 : what == 1 ? 0.7 : what == 2 ? 0.8 : what == 3 ? 0.9 : what == 4 ? 1.05 : 0.75;
  for (int i = 0; i < N; i++) {
    double r = (2 * cw[i] - 1) + sig * gauss();
    if (what == 5) { r = gauss(); }                               /* noise alone */
    if (what == 6) { r = floor(r * 2 + 0.5) / 2; }                /* ties, zeros */
    if (what == 7) { r = (r >= 0 ? 1 : -1) * (1 + (int)(rnd() % 3)); }   /* three magnitudes */
    llr[i] = (float)(2 * r / (sig * sig));
  }
  memset(apmask, 0, N);
  const int ap = (kind / 8) % 6;
  if (ap == 1) { for (int i = 0; i < 29; i++) { apmask[i] = 1; } }           /* a call known */
  if (ap == 2) { for (int i = 0; i < 77; i++) { if (rnd() % 4 == 0) { apmask[i] = 1; } } }
  if (ap == 3) { for (int i = 0; i < 91; i++) { if (rnd() % 10 == 0) { apmask[i] = 1; } } }
  if (ap == 4) { for (int i = 0; i < N; i++) { if (rnd() % 6 == 0) { apmask[i] = 1; } } }
  if (ap == 5) { for (int i = 0; i < 77; i++) { apmask[i] = 1; } llr[3] = 0; llr[90] = -0.0f; }
  /* AP sets the masked bits' LLRs large, as ft8b does */
  if (ap == 1 || ap == 5) { for (int i = 0; i < N; i++) { if (apmask[i]) { llr[i] = (2 * cw[i] - 1) * 50.0f; } } }
  const int odd = (kind / 48) % 40;
  if (odd == 37) { llr[rnd() % N] = INFINITY; }
  if (odd == 38) { llr[rnd() % N] = -INFINITY; llr[rnd() % N] = INFINITY; }
  if (odd == 39) { llr[rnd() % N] = NAN; }
}

static int run(int k, int ndeep, int trials) {
  int bad = 0, crcok = 0;
  for (int t = 0; t < trials; t++) {
    float llr[N], la[N], lb[N], da = -1, db = -1;
    int8_t apm[N], aa[N], ab[N], ma[91], mb[91], ca[N], cb[N];
    int na = 12345, nb = 12345, ka = k, kb = k, ea = ndeep, eb = ndeep;
    make(t, llr, apm);
    memcpy(la, llr, sizeof(llr)); memcpy(lb, llr, sizeof(llr)); memcpy(aa, apm, N); memcpy(ab, apm, N);
    memset(ma, 7, 91); memset(mb, 7, 91); memset(ca, 7, N); memset(cb, 7, N);
    osd174_91_(la, &ka, aa, &ea, ma, ca, &na, &da);
    osd174_91_c_(lb, &kb, ab, &eb, mb, cb, &nb, &db);
    const int same = !memcmp(ma, mb, 91) && !memcmp(ca, cb, N) && na == nb && !memcmp(&da, &db, sizeof(float)) && ea == eb &&
                     ka == kb && !memcmp(la, lb, sizeof(la)) && !memcmp(aa, ab, N);
    if (na > 0) { crcok++; }
    if (!same && bad++ < 5) {
      int dc = 0;
      unsigned ua, ub;
      for (int i = 0; i < N; i++) { dc += ca[i] != cb[i]; }
      memcpy(&ua, &da, sizeof(ua)); memcpy(&ub, &db, sizeof(ub));
      printf("  DIFF trial %d (kind %d): nhard %d/%d dmin %.9g/%.9g (%08x/%08x) cw differs in %d bits, ndeep after %d/%d\n",
             t, t % 8, na, nb, (double)da, (double)db, ua, ub, dc, ea, eb);
    }
  }
  printf("%s k %d ndeep %d: %d trials, %d differ (a codeword with a good CRC in %d)\n", bad ? "FAIL" : "ok  ", k, ndeep, trials, bad, crcok);
  return bad;
}

int main(int argc, char **argv) {
  static const int TRIALS[] = { 2000, 2000, 6000, 2000, 200 };       /* ndeep 0..4; 2 is what FT8 and FT4 use */
  const int k = argc > 1 ? atoi(argv[1]) : 91;
  int bad = 0;
  if (k < 77 || k > 91) { fprintf(stderr, "usage: %s [K 77..91]\n", argv[0]); return 2; }
  s = 88172645463325252ull;
  for (int ndeep = 0; ndeep <= 4; ndeep++) { bad += run(k, ndeep, k == 91 ? TRIALS[ndeep] : TRIALS[ndeep] / 4); }
  printf("%s\n", bad ? "FAIL" : "PASS");
  return bad != 0;
}
