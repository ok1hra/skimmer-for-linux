#pragma once
#include <span>
#include <algorithm>
#include <cstddef>
namespace webrtc {
constexpr size_t kMaxNumberOfAudioChannels = 24;
template <typename T> using MonoView = std::span<T>;
template <typename T> class InterleavedView {
 public:
  InterleavedView(T* d, size_t spc, size_t nch) : d_(d), spc_(spc), nch_(nch) {}
  size_t samples_per_channel() const { return spc_; }
  size_t num_channels() const { return nch_; }
  T& operator[](size_t i) const { return d_[i]; }
  MonoView<T> AsMono() const { return MonoView<T>(d_, spc_); }
 private:
  T* d_; size_t spc_, nch_;
};
template <typename D, typename S> void CopySamples(D dst, S src) { std::copy(src.begin(), src.end(), dst.begin()); }
}
