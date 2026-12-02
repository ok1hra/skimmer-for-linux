#pragma once
#include <vector>
#include <span>
#include <cstddef>
namespace webrtc { template <typename T> class BufferT { public: const T* data() const { return v.data(); } size_t size() const { return v.size(); } bool empty() const { return v.empty(); } operator std::span<const T>() const { return {v.data(), v.size()}; } std::vector<T> v; }; }
