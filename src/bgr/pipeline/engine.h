#pragma once
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "bgr/index.h"
#include "bgr/pipeline/job_queue.h"
#include "bgr/repair/repairer.h"

namespace bgr {

enum class Version : uint8_t { LazyOnly, Inline, Background, Rebuild };
enum class TriggerKind : uint8_t { EveryDelete, InDegree, Backlog };

Version parse_version(const std::string& s);
TriggerKind parse_trigger(const std::string& s);
std::string to_string(Version v);
std::string to_string(TriggerKind t);

struct EngineConfig {
  Version version = Version::Background;
  TriggerKind trigger = TriggerKind::EveryDelete;
  uint32_t tau_trig = 0;       // in-degree trigger threshold; 0 = R/8 (CONDA §3.2.2)
  uint32_t defer_limit = 0;    // in-degree trigger: release deferred jobs at this count; 0 = never
  uint32_t backlog_limit = 1;  // backlog trigger: release all parked jobs at this count
  uint32_t workers = 1;        // background only
  RepairConfig repair;
};

// One record per executed repair job.
struct RepairRecord {
  RepairJob job;
  RepairOutcome out;
  uint64_t dequeue_ns = 0;
  uint16_t thread = 0;  // worker index, or 0xFFFF for inline
};

// The foreground/background split (SPFresh §4.2 Updater / Local Rebuilder).
// delete() tombstones and hands the job to the trigger; the trigger releases
// jobs to the executor, which is the calling thread (inline) or the worker
// pool (background). lazy_only and rebuild never repair.
class Engine {
 public:
  Engine(Index& idx, const EngineConfig& cfg);
  ~Engine();
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  // Foreground operations. remove() and insert() may be called from several
  // threads; the runner uses one update thread.
  bool remove(uint32_t label, uint32_t round);
  NodeId insert(uint32_t label, const float* x, SearchScratch& s, PruneScratch& ps) {
    return idx_->insert(label, x, s, ps);
  }

  // Releases every parked job now (end of run, tests).
  void flush_parked(uint32_t round);
  // Waits until the queue is empty and no worker is running a job.
  void wait_idle();
  // Stops the workers. drain = finish queued jobs first.
  void stop(bool drain);

  // Repair debt: tombstoned nodes whose repair has not run yet.
  uint64_t backlog() const { return deleted_.load() - repaired_.load(); }
  uint64_t queued() const { return queue_.size() + queue_.in_flight(); }
  uint64_t parked() const;
  uint64_t deletes() const { return deleted_.load(); }
  uint64_t repairs_done() const { return repaired_.load(); }

  // Moves out every repair record so far (merging per-thread buffers).
  std::vector<RepairRecord> take_records();

  Index& index() { return *idx_; }
  // Rebuild version only, with all foreground threads paused.
  void replace_index(Index& fresh);
  const EngineConfig& config() const { return cfg_; }
  uint32_t tau_trig() const { return tau_trig_; }

 private:
  void release(std::vector<RepairJob>& jobs);
  void worker_loop(uint16_t id);
  bool repairs() const { return cfg_.version == Version::Inline || cfg_.version == Version::Background; }

  Index* idx_;
  EngineConfig cfg_;
  std::unique_ptr<Repairer> repairer_;
  uint32_t tau_trig_;
  JobQueue queue_;
  std::vector<std::thread> workers_;
  std::vector<std::vector<RepairRecord>> worker_records_;
  std::vector<std::unique_ptr<std::mutex>> worker_record_mu_;
  std::mutex inline_mu_;  // serializes inline repairs and guards inline_records_
  std::vector<RepairRecord> inline_records_;
  mutable std::mutex park_mu_;
  std::vector<RepairJob> parked_;  // backlog trigger, or in-degree deferred list
  std::atomic<uint64_t> deleted_{0}, repaired_{0};
  bool stopped_ = false;
};

// Rebuild version: a fresh index over the live points of `old`, same
// parameters and capacity, built with the static Vamana build.
std::unique_ptr<Index> rebuild_from_live(const Index& old, uint32_t threads, uint64_t seed);

}  // namespace bgr
