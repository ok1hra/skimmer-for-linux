#pragma once
#include <cstdint>
namespace webrtc {
// modules/include/module_common_types_public.h: IsNewerTimestamp = IsNewer<uint32_t>
inline bool IsNewerTimestamp(uint32_t t, uint32_t prev) {
  if (t - prev == 0x80000000u) return t > prev;
  return t != prev && static_cast<uint32_t>(t - prev) < 0x80000000u;
}
class PacketBuffer { public:
  static bool IsObsoleteTimestamp(uint32_t timestamp, uint32_t timestamp_limit, uint32_t horizon_samples) {
    return IsNewerTimestamp(timestamp_limit, timestamp) && (horizon_samples == 0 || IsNewerTimestamp(timestamp, timestamp_limit - horizon_samples)); } }; }
