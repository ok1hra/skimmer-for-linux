/* drtty_cf.h — DeepRTTY's shapes for conformer.inc (the encoders
 * drtty_enc_{generic,sse,avx2}.c include it before the encoder).
 *
 * Part of IonoSpotter. GPL-3.0-or-later.
 */
#pragma once

#include "drtty_encoder.h"

#define CF_D           DRTTY_D
#define CF_FF          DRTTY_FF
#define CF_HEADS       DRTTY_HEADS
#define CF_HEAD_DIM    DRTTY_HEAD_DIM
#define CF_HEAD_PAD    DRTTY_HEAD_PAD
#define CF_LAYERS      DRTTY_LAYERS
#define CF_DW_KERNEL   DRTTY_DW_KERNEL
#define CF_FEAT        DRTTY_FEAT
#define CF_CLASSES_PAD DRTTY_CLASSES_PAD
#define CF_NET         DrttyNet
#define CF_LAYER       DrttyLayer
/* q and k each scaled by 36^-1/4 = 1/sqrt(6), the model's float constant
 * 0.40824830532… (PyTorch's scaled_dot_product_attention, split) */
#define CF_QK_SCALE    0.40824829046386301637f
