#pragma once
#include <cstdint>

namespace bgr {

// Squared L2 distance. Sixteen independent accumulators let the compiler map
// the inner loop onto SIMD lanes (NEON on ARM, SSE/AVX on x86) without
// -ffast-math, because no floating-point reassociation is needed. The final
// reduction order is fixed, so results are identical run to run.
inline float l2sq(const float* __restrict a, const float* __restrict b, uint32_t dim) {
  constexpr uint32_t kW = 16;
  float acc[kW] = {};
  uint32_t i = 0;
  for (; i + kW <= dim; i += kW) {
    for (uint32_t j = 0; j < kW; ++j) {
      const float d = a[i + j] - b[i + j];
      acc[j] += d * d;
    }
  }
  float tail = 0.0f;
  for (; i < dim; ++i) {
    const float d = a[i] - b[i];
    tail += d * d;
  }
  for (uint32_t j = 0; j < kW; j += 2) acc[j] += acc[j + 1];
  for (uint32_t j = 0; j < kW; j += 4) acc[j] += acc[j + 2];
  for (uint32_t j = 0; j < kW; j += 8) acc[j] += acc[j + 4];
  return acc[0] + acc[8] + tail;
}

// Plain scalar version, used by tests to check l2sq.
inline float l2sq_scalar(const float* a, const float* b, uint32_t dim) {
  double s = 0;
  for (uint32_t i = 0; i < dim; ++i) {
    const double d = static_cast<double>(a[i]) - static_cast<double>(b[i]);
    s += d * d;
  }
  return static_cast<float>(s);
}

inline void prefetch(const void* p) {
  __builtin_prefetch(p, 0, 3);
}

}  // namespace bgr
