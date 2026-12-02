#pragma once
#include <algorithm>
namespace webrtc {
template <typename R = void, typename A, typename B> constexpr auto SafeMin(A a, B b) { if constexpr (std::is_void_v<R>) return a < b ? a : (A)b; else return (R)(a < b ? a : b); }
template <typename T, typename L, typename H> constexpr T SafeClamp(T x, L lo, H hi) { return x < (T)lo ? (T)lo : x > (T)hi ? (T)hi : x; }
}
