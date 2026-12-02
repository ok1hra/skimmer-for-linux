#pragma once
#include <limits>
#include <type_traits>
namespace webrtc {
template <typename D, typename S> constexpr D dchecked_cast(S v) { return static_cast<D>(v); }
template <typename D, typename S> constexpr D saturated_cast(S v) {
  if constexpr (std::is_floating_point_v<S>) { if (v > (S)std::numeric_limits<D>::max()) return std::numeric_limits<D>::max(); if (v < (S)std::numeric_limits<D>::lowest()) return std::numeric_limits<D>::lowest(); return static_cast<D>(v); }
  else {
    using W = long double;
    if ((W)v > (W)std::numeric_limits<D>::max()) return std::numeric_limits<D>::max();
    if ((W)v < (W)std::numeric_limits<D>::lowest()) return std::numeric_limits<D>::lowest();
    return static_cast<D>(v);
  }
}
}
