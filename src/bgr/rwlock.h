#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

namespace bgr {

inline void cpu_relax() {
#if defined(__x86_64__) || defined(_M_X64)
  _mm_pause();
#elif defined(__aarch64__)
  asm volatile("yield" ::: "memory");
#endif
}

inline void backoff(uint32_t& spins) {
  if (++spins < 64) {
    cpu_relax();
  } else {
    std::this_thread::yield();
  }
}

// Four-byte reader-writer spinlock (docs/decisions.md ADR-006). Bit 31 is the
// writer flag; the low 31 bits count readers. A writer first claims the flag,
// which stops new readers, then waits for current readers to leave.
class RWSpinLock {
 public:
  void lock_shared() {
    uint32_t spins = 0;
    for (;;) {
      uint32_t v = s_.load(std::memory_order_relaxed);
      if (!(v & kWriter) &&
          s_.compare_exchange_weak(v, v + 1, std::memory_order_acquire, std::memory_order_relaxed))
        return;
      backoff(spins);
    }
  }
  void unlock_shared() { s_.fetch_sub(1, std::memory_order_release); }

  void lock() {
    uint32_t spins = 0;
    for (;;) {
      uint32_t v = s_.load(std::memory_order_relaxed);
      if (!(v & kWriter) && s_.compare_exchange_weak(v, v | kWriter, std::memory_order_acquire,
                                                     std::memory_order_relaxed))
        break;
      backoff(spins);
    }
    spins = 0;
    while ((s_.load(std::memory_order_acquire) & ~kWriter) != 0) backoff(spins);
  }
  void unlock() { s_.fetch_and(~kWriter, std::memory_order_release); }

 private:
  static constexpr uint32_t kWriter = 1u << 31;
  std::atomic<uint32_t> s_{0};
};
static_assert(sizeof(RWSpinLock) == 4);

class SharedGuard {
 public:
  explicit SharedGuard(RWSpinLock& l) : l_(l) { l_.lock_shared(); }
  ~SharedGuard() { l_.unlock_shared(); }
  SharedGuard(const SharedGuard&) = delete;
  SharedGuard& operator=(const SharedGuard&) = delete;

 private:
  RWSpinLock& l_;
};

class ExclusiveGuard {
 public:
  explicit ExclusiveGuard(RWSpinLock& l) : l_(l) { l_.lock(); }
  ~ExclusiveGuard() { l_.unlock(); }
  ExclusiveGuard(const ExclusiveGuard&) = delete;
  ExclusiveGuard& operator=(const ExclusiveGuard&) = delete;

 private:
  RWSpinLock& l_;
};

// Exclusive locks on several nodes, always taken in ascending id order
// (CLAUDE.md). The current code never needs more than one node lock at a time
// (ADR-007); this exists for code that must, and is tested.
template <class LockArray>
class LockSet {
 public:
  LockSet(LockArray& locks, std::vector<uint32_t> ids) : locks_(locks), ids_(std::move(ids)) {
    std::sort(ids_.begin(), ids_.end());
    ids_.erase(std::unique(ids_.begin(), ids_.end()), ids_.end());
    for (uint32_t id : ids_) locks_[id].lock();
  }
  ~LockSet() {
    for (auto it = ids_.rbegin(); it != ids_.rend(); ++it) locks_[*it].unlock();
  }
  LockSet(const LockSet&) = delete;
  LockSet& operator=(const LockSet&) = delete;
  const std::vector<uint32_t>& ids() const { return ids_; }

 private:
  LockArray& locks_;
  std::vector<uint32_t> ids_;
};

}  // namespace bgr
