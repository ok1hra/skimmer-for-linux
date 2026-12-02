/* drtty_enc_generic.c — the DeepRTTY encoder on plain arrays of 8 floats:
 * every CPU, and the reference the other encoders are held to (gate
 * drtty-kernel). Built with -ffp-contract=off, so a · b + c rounds twice
 * wherever it is compiled.
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#include "drtty_cf.h"

#include "nn_v8_generic.h"

#define CF_ENCODE   drtty_encode_generic
#define CF_MATMUL   drtty_matmul_generic
#define CF_ATT_ROWS 2
#define CF_DW_VECS  9
#include "conformer.inc"

size_t drtty_work_floats(unsigned T1) {
  const size_t T1p = (T1 + 15u) & ~15u;
  const size_t big = 3 * CF_D > CF_FF ? 3 * CF_D : CF_FF;
  return (size_t)T1 * (2 * CF_D + CF_ZD + big) + T1p * (CF_HEAD_DIM + CF_HEAD_PAD + 6);
}
