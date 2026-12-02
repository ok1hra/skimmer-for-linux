#pragma once
#include "modules/audio_coding/codecs/cng/webrtc_cng.h"
namespace webrtc { class DecoderDatabase { public: ComfortNoiseDecoder* GetActiveCngDecoder() { return nullptr; } }; }
