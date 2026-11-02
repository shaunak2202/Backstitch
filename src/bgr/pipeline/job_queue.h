#pragma once
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <vector>

#include "bgr/repair/job.h"

namespace bgr {

// Two-lane FIFO of repair jobs (docs/design.md §10). Urgent jobs are always
// taken before Deferred ones. One mutex: job rates are thousands per second,
// far below where a mutex matters, and it keeps TSan reports readable.
class JobQueue {
 public:
  void push(const RepairJob& j) {
    {
      std::lock_guard<std::mutex> g(m_);
      lane(j.lane).push_back(j);
    }
    cv_.notify_one();
  }
  void push_batch(const std::vector<RepairJob>& jobs) {
    {
      std::lock_guard<std::mutex> g(m_);
      for (const auto& j : jobs) lane(j.lane).push_back(j);
    }
    cv_.notify_all();
  }
  // Blocks until a job is available or the queue is closed. After close():
  // with drain, remaining jobs are still handed out; without, none are.
  std::optional<RepairJob> pop() {
    std::unique_lock<std::mutex> g(m_);
    cv_.wait(g, [&] { return closed_ || !urgent_.empty() || !deferred_.empty(); });
    if (closed_ && !drain_) return std::nullopt;
    auto& q = !urgent_.empty() ? urgent_ : deferred_;
    if (q.empty()) return std::nullopt;  // closed and drained
    RepairJob j = q.front();
    q.pop_front();
    ++in_flight_;
    return j;
  }
  void done() {
    std::lock_guard<std::mutex> g(m_);
    --in_flight_;
    if (urgent_.empty() && deferred_.empty() && in_flight_ == 0) idle_cv_.notify_all();
  }
  // Waits until no job is queued or running.
  void wait_idle() {
    std::unique_lock<std::mutex> g(m_);
    idle_cv_.wait(g, [&] { return urgent_.empty() && deferred_.empty() && in_flight_ == 0; });
  }
  void close(bool drain) {
    {
      std::lock_guard<std::mutex> g(m_);
      closed_ = true;
      drain_ = drain;
    }
    cv_.notify_all();
  }
  size_t size() const {
    std::lock_guard<std::mutex> g(m_);
    return urgent_.size() + deferred_.size();
  }
  size_t in_flight() const {
    std::lock_guard<std::mutex> g(m_);
    return in_flight_;
  }

 private:
  std::deque<RepairJob>& lane(Lane l) { return l == Lane::Urgent ? urgent_ : deferred_; }
  mutable std::mutex m_;
  std::condition_variable cv_, idle_cv_;
  std::deque<RepairJob> urgent_, deferred_;
  size_t in_flight_ = 0;
  bool closed_ = false, drain_ = true;
};

}  // namespace bgr
