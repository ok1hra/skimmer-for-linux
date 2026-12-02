#pragma once
namespace webrtc { struct NetEq {
  enum class Operation { kNormal, kMerge, kExpand, kAccelerate, kFastAccelerate, kPreemptiveExpand, kRfc3389Cng, kRfc3389CngNoPacket, kCodecInternalCng, kDtmf, kUndefined };
  enum class Mode { kNormal, kExpand, kMerge, kAccelerateSuccess, kAccelerateLowEnergy, kAccelerateFail, kPreemptiveExpandSuccess, kPreemptiveExpandLowEnergy, kPreemptiveExpandFail, kRfc3389Cng, kCodecInternalCng, kCodecPlc, kDtmf, kError, kUndefined }; }; }
