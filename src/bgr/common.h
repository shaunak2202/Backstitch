#pragma once
#include <chrono>
#include <cstdint>
#include <limits>

namespace bgr {

using NodeId = uint32_t;
inline constexpr NodeId kInvalidId = std::numeric_limits<NodeId>::max();
// Slot 0 is the frozen start node: a copy of the initial medoid that is never
// deleted or returned (docs/decisions.md ADR-005).
inline constexpr NodeId kStartNode = 0;
inline constexpr uint32_t kNoLabel = std::numeric_limits<uint32_t>::max();

inline uint64_t now_ns() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

// splitmix64: small, fast and fully determined by the seed on every platform
// (std::mt19937 is too, but std:: distributions are not, so we avoid them).
class Rng {
 public:
  explicit Rng(uint64_t seed) : s_(seed) {}
  uint64_t next() {
    uint64_t z = (s_ += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
  }
  // Uniform in [0, n). Lemire's multiply-shift; the tiny bias is irrelevant here.
  uint64_t below(uint64_t n) {
    __extension__ typedef unsigned __int128 u128;  // __extension__: GCC -Wpedantic rejects bare __int128
    return static_cast<uint64_t>((static_cast<u128>(next()) * n) >> 64);
  }
  double uniform() { return static_cast<double>(next() >> 11) * 0x1.0p-53; }
  double normal();  // Box-Muller, defined in dataset_io.cpp

 private:
  uint64_t s_;
};

}  // namespace bgr
