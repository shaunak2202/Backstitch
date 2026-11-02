#include "bgr/pipeline/engine.h"

#include <stdexcept>

namespace bgr {

Version parse_version(const std::string& s) {
  if (s == "lazy_only") return Version::LazyOnly;
  if (s == "inline") return Version::Inline;
  if (s == "background") return Version::Background;
  if (s == "rebuild") return Version::Rebuild;
  throw std::invalid_argument("unknown version: " + s);
}
TriggerKind parse_trigger(const std::string& s) {
  if (s == "every_delete") return TriggerKind::EveryDelete;
  if (s == "indegree") return TriggerKind::InDegree;
  if (s == "backlog") return TriggerKind::Backlog;
  throw std::invalid_argument("unknown trigger: " + s);
}
std::string to_string(Version v) {
  switch (v) {
    case Version::LazyOnly: return "lazy_only";
    case Version::Inline: return "inline";
    case Version::Background: return "background";
    case Version::Rebuild: return "rebuild";
  }
  return "?";
}
std::string to_string(TriggerKind t) {
  switch (t) {
    case TriggerKind::EveryDelete: return "every_delete";
    case TriggerKind::InDegree: return "indegree";
    case TriggerKind::Backlog: return "backlog";
  }
  return "?";
}

Engine::Engine(Index& idx, const EngineConfig& cfg)
    : idx_(&idx),
      cfg_(cfg),
      repairer_(std::make_unique<Repairer>(idx, cfg.repair)),
      tau_trig_(cfg.tau_trig ? cfg.tau_trig : idx.params().R / 8) {
  if (cfg_.version == Version::Background) {
    if (cfg_.workers == 0) throw std::invalid_argument("background version needs at least one worker");
    worker_records_.resize(cfg_.workers);
    for (uint32_t i = 0; i < cfg_.workers; ++i) worker_record_mu_.push_back(std::make_unique<std::mutex>());
    for (uint16_t i = 0; i < cfg_.workers; ++i) workers_.emplace_back([this, i] { worker_loop(i); });
  }
}

Engine::~Engine() { stop(false); }

bool Engine::remove(uint32_t label, uint32_t round) {
  const NodeId d = idx_->slot_of_label(label);
  if (d == kInvalidId || !idx_->mark_deleted(d)) return false;  // the cheap foreground step
  deleted_.fetch_add(1);
  if (!repairs()) return true;

  RepairJob job{d, round, now_ns(), Lane::Urgent};
  std::vector<RepairJob> ready;
  switch (cfg_.trigger) {
    case TriggerKind::EveryDelete:
      ready.push_back(job);
      break;
    case TriggerKind::InDegree: {
      // Urgent if some live out-neighbor's live in-degree is now <= tau_trig.
      if (repairer_->risk(d) <= static_cast<int32_t>(tau_trig_)) {
        ready.push_back(job);
      } else {
        std::lock_guard<std::mutex> g(park_mu_);
        job.lane = Lane::Deferred;
        parked_.push_back(job);
        if (cfg_.defer_limit && parked_.size() >= cfg_.defer_limit) ready.swap(parked_);
      }
      break;
    }
    case TriggerKind::Backlog: {
      std::lock_guard<std::mutex> g(park_mu_);
      parked_.push_back(job);
      if (parked_.size() >= cfg_.backlog_limit) ready.swap(parked_);
      break;
    }
  }
  if (!ready.empty()) release(ready);
  return true;
}

void Engine::release(std::vector<RepairJob>& jobs) {
  const uint64_t t = now_ns();
  for (auto& j : jobs) j.enqueue_ns = t;
  if (cfg_.version == Version::Background) {
    queue_.push_batch(jobs);
    return;
  }
  // Inline: the calling thread repairs before delete() returns.
  std::lock_guard<std::mutex> g(inline_mu_);
  for (const auto& j : jobs) {
    RepairRecord r;
    r.job = j;
    r.dequeue_ns = now_ns();
    r.out = repairer_->repair(j);
    r.thread = 0xFFFF;
    inline_records_.push_back(r);
    repaired_.fetch_add(1);
  }
}

void Engine::worker_loop(uint16_t id) {
  while (auto j = queue_.pop()) {
    RepairRecord r;
    r.job = *j;
    r.dequeue_ns = now_ns();
    r.out = repairer_->repair(*j);
    r.thread = id;
    {
      std::lock_guard<std::mutex> g(*worker_record_mu_[id]);
      worker_records_[id].push_back(r);
    }
    repaired_.fetch_add(1);
    queue_.done();
  }
}

void Engine::flush_parked(uint32_t) {
  std::vector<RepairJob> ready;
  {
    std::lock_guard<std::mutex> g(park_mu_);
    ready.swap(parked_);
  }
  if (!ready.empty() && repairs()) release(ready);
}

uint64_t Engine::parked() const {
  std::lock_guard<std::mutex> g(park_mu_);
  return parked_.size();
}

void Engine::wait_idle() {
  if (cfg_.version == Version::Background) queue_.wait_idle();
}

void Engine::stop(bool drain) {
  if (stopped_) return;
  stopped_ = true;
  queue_.close(drain);
  for (auto& t : workers_) t.join();
  workers_.clear();
}

std::vector<RepairRecord> Engine::take_records() {
  std::vector<RepairRecord> all;
  {
    std::lock_guard<std::mutex> g(inline_mu_);
    all.swap(inline_records_);
  }
  for (size_t i = 0; i < worker_records_.size(); ++i) {
    std::lock_guard<std::mutex> g(*worker_record_mu_[i]);
    all.insert(all.end(), worker_records_[i].begin(), worker_records_[i].end());
    worker_records_[i].clear();
  }
  return all;
}

void Engine::replace_index(Index& fresh) {
  if (cfg_.version != Version::Rebuild) throw std::logic_error("replace_index is for the rebuild version");
  idx_ = &fresh;
  repairer_ = std::make_unique<Repairer>(fresh, cfg_.repair);
  // Every tombstone is gone from the new graph.
  repaired_.store(deleted_.load());
}

std::unique_ptr<Index> rebuild_from_live(const Index& old, uint32_t threads, uint64_t seed) {
  const std::vector<NodeId> live = old.live_nodes();
  const uint32_t dim = old.dim();
  std::vector<float> data(static_cast<size_t>(live.size()) * dim);
  std::vector<uint32_t> labels(live.size());
  uint32_t max_label = 0;
  for (size_t i = 0; i < live.size(); ++i) {
    std::copy(old.vec(live[i]), old.vec(live[i]) + dim, data.begin() + static_cast<std::ptrdiff_t>(i * dim));
    labels[i] = old.label(live[i]);
    max_label = std::max(max_label, labels[i]);
  }
  auto fresh = std::make_unique<Index>(old.params());
  // Keep room for every label the trace may still insert.
  fresh->reserve_labels(std::max(max_label + 1, old.label_capacity()));
  fresh->build(data.data(), labels.data(), static_cast<uint32_t>(live.size()), threads, seed);
  return fresh;
}

}  // namespace bgr
