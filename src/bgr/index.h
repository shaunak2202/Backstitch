#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "bgr/common.h"
#include "bgr/distance.h"
#include "bgr/rwlock.h"

namespace bgr {

struct IndexParams {
  uint32_t dim = 0;
  uint32_t capacity = 0;    // total slots including the start node
  uint32_t R = 64;          // strict out-degree bound; every prune targets R
  uint32_t R_relaxed = 65;  // Greator R' (§6): reverse-edge additions may fill up to R'
  uint32_t L_build = 100;
  float alpha = 1.2f;
  uint32_t build_passes = 2;  // FreshDiskANN §5: "two passes of refinement"
};

enum class NodeState : uint8_t { Empty = 0, Live = 1, Deleted = 2, Repaired = 3, Detached = 4 };

// Tombstoned = any state after Live. Repair treats all of these as LD.
inline bool is_tombstoned(NodeState s) {
  return s >= NodeState::Deleted;
}

// Bounded, distance-sorted candidate list for GreedySearch (FreshDiskANN Alg. 1).
class CandidateList {
 public:
  struct Entry {
    float dist;
    NodeId id;
    bool expanded;
  };
  void reset(uint32_t capacity) {
    cap_ = capacity;
    size_ = 0;
    cursor_ = 0;
    if (data_.size() < capacity + 1) data_.resize(capacity + 1);
  }
  // Inserts if it fits within the L closest seen so far.
  void insert(NodeId id, float dist) {
    if (size_ == cap_ && dist >= data_[size_ - 1].dist) return;
    uint32_t lo = 0, hi = size_;
    while (lo < hi) {
      const uint32_t mid = (lo + hi) / 2;
      if (data_[mid].dist < dist || (data_[mid].dist == dist && data_[mid].id < id))
        lo = mid + 1;
      else
        hi = mid;
    }
    for (uint32_t i = (size_ < cap_ ? size_ : cap_ - 1); i > lo; --i) data_[i] = data_[i - 1];
    data_[lo] = {dist, id, false};
    if (size_ < cap_) ++size_;
    if (lo < cursor_) cursor_ = lo;
  }
  bool has_unexpanded() const { return cursor_ < size_; }
  // Returns the closest unexpanded entry and marks it expanded.
  Entry pop_closest_unexpanded() {
    Entry& e = data_[cursor_];
    e.expanded = true;
    const Entry out = e;
    while (cursor_ < size_ && data_[cursor_].expanded) ++cursor_;
    return out;
  }
  uint32_t size() const { return size_; }
  const Entry& operator[](uint32_t i) const { return data_[i]; }

 private:
  std::vector<Entry> data_;
  uint32_t cap_ = 0, size_ = 0, cursor_ = 0;
};

// Per-thread scratch space for searches. Never shared between threads.
struct SearchScratch {
  explicit SearchScratch(uint32_t capacity) : tag(capacity, 0) {}
  std::vector<uint32_t> tag;  // tag[i] == epoch means i was already seen
  uint32_t epoch = 0;
  CandidateList pool;
  std::vector<NodeId> expanded;  // V in FreshDiskANN Alg. 1, in expansion order
  std::vector<NodeId> nbrs;
  void next_epoch() {
    if (++epoch == 0) {
      std::fill(tag.begin(), tag.end(), 0);
      epoch = 1;
    }
  }
};

struct SearchStats {
  uint32_t hops = 0;
  uint32_t dist_cmps = 0;
  uint32_t tombstoned_expanded = 0;  // "hidden but not yet bypassed" nodes used for routing
};

struct PruneScratch {
  struct Cand {
    float dist;
    NodeId id;
  };
  std::vector<Cand> cand;
  std::vector<uint8_t> removed;
  std::vector<NodeId> tmp;
};

struct InvariantReport {
  bool ok = true;
  std::string first_error;
  uint64_t nodes_checked = 0;
  uint64_t edges = 0;
  void fail(const std::string& msg) {
    if (ok) first_error = msg;
    ok = false;
  }
};

class Index {
 public:
  explicit Index(const IndexParams& p);
  Index(const Index&) = delete;
  Index& operator=(const Index&) = delete;

  const IndexParams& params() const { return p_; }
  uint32_t dim() const { return p_.dim; }
  uint32_t capacity() const { return p_.capacity; }
  // Number of slots handed out so far (including the start node).
  uint32_t size() const { return next_slot_.load(std::memory_order_acquire); }

  // Static Vamana build over rows [0, n) of data (FreshDiskANN §5 / DiskANN):
  // random R-regular start graph, then build_passes passes (alpha = 1 first).
  void build(const float* data, const uint32_t* labels, uint32_t n, uint32_t threads, uint64_t seed);

  // GreedySearch (FreshDiskANN Alg. 1) from the start node. Fills s.pool and
  // s.expanded with internal ids, tombstoned nodes included (they route).
  void greedy_search(const float* q, uint32_t L, SearchScratch& s, SearchStats* st = nullptr) const;
  // Top-k live labels (rule 4: tombstoned nodes are filtered from results).
  void search(const float* q, uint32_t k, uint32_t L, SearchScratch& s, std::vector<uint32_t>& out,
              SearchStats* st = nullptr) const;

  // FreshDiskANN Alg. 2 with Greator's relaxed reverse-edge limit R'.
  NodeId insert(uint32_t label, const float* x, SearchScratch& s, PruneScratch& ps);
  // Lazy delete: tombstone only. Returns false if the node was not live.
  bool mark_deleted(NodeId id);

  // ---- node accessors -------------------------------------------------
  const float* vec(NodeId id) const { return vectors_.get() + static_cast<size_t>(id) * p_.dim; }
  NodeState state(NodeId id) const { return state_[id].load(std::memory_order_acquire); }
  bool is_live(NodeId id) const { return state(id) == NodeState::Live; }
  uint32_t label(NodeId id) const { return labels_[id]; }
  int32_t in_degree(NodeId id) const { return in_deg_[id].load(std::memory_order_relaxed); }
  int32_t live_in_degree(NodeId id) const {
    return in_deg_[id].load(std::memory_order_relaxed) - dead_in_[id].load(std::memory_order_relaxed);
  }
  float dist(NodeId a, NodeId b) const { return l2sq(vec(a), vec(b), p_.dim); }

  // Copies N_out(id) under a shared lock.
  void copy_neighbors(NodeId id, std::vector<NodeId>& out) const;
  // Size of N_out(id) without locking (approximate under concurrency).
  uint32_t degree_unlocked(NodeId id) const { return adj(id)[0]; }

  // The single write path for adjacency lists. Takes lock(u) exclusively,
  // copies N_out(u) into `list`, and calls f(state_of_u, list). If f returns
  // true, the list is sanitized (self loops, duplicates, and *newly added*
  // targets that are not live are dropped), written back, and the in-degree
  // counters are updated. Returns whether the list changed.
  template <class F>
  bool update_list(NodeId u, std::vector<NodeId>& list, F&& f);

  // Adds the reverse edge (j -> p) as in FreshDiskANN Alg. 2, pruning with
  // RobustPrune to R only when |N_out(j) ∪ {p}| > R'. Skips tombstoned j.
  struct EdgeAdd {
    bool added = false;   // p is in N_out(j) afterwards and was not before
    bool pruned = false;  // RobustPrune ran
  };
  EdgeAdd add_reverse_edge(NodeId j, NodeId p, PruneScratch& ps);

  // Called after repair: Deleted -> Repaired, then detach if unreferenced.
  void mark_repaired(NodeId d);
  // Repaired and in-degree 0 -> clear N_out(d) and mark Detached.
  bool detach_if_unreferenced(NodeId d);

  // ---- whole-graph checks (call when quiescent unless noted) -----------
  InvariantReport check_invariants(bool check_counters) const;
  // Live nodes not reachable from the start node, following all edges
  // (tombstoned nodes route). Safe to call concurrently; then approximate.
  uint64_t count_unreachable_live() const;
  // In-degree histogram of live nodes over live in-degree.
  std::vector<uint64_t> live_in_degree_histogram() const;
  uint64_t count_state(NodeState s) const;
  // Exact recount of in-degrees from the lists (tests).
  void recount(std::vector<int32_t>& in_deg, std::vector<int32_t>& dead_in) const;

  void save(const std::string& path) const;
  static std::unique_ptr<Index> load(const std::string& path, uint32_t capacity_override = 0);

  // Ids of all live data nodes (excludes the start node).
  std::vector<NodeId> live_nodes() const;
  // Slot of a label, or kInvalidId. Labels are dense dataset/trace ids.
  NodeId slot_of_label(uint32_t label) const;

 private:
  uint32_t* adj(NodeId id) { return adj_.get() + static_cast<size_t>(id) * stride_; }
  const uint32_t* adj(NodeId id) const { return adj_.get() + static_cast<size_t>(id) * stride_; }
  void write_list_and_counters(NodeId u, NodeState su, const std::vector<NodeId>& old_list,
                               std::vector<NodeId>& new_list);
  NodeId allocate_slot(uint32_t label, const float* x);
  void link_new_node(NodeId p, SearchScratch& s, PruneScratch& ps, float alpha);

  IndexParams p_;
  uint32_t stride_;  // 1 + R'
  std::unique_ptr<float[]> vectors_;
  std::unique_ptr<uint32_t[]> adj_;
  std::unique_ptr<RWSpinLock[]> locks_;
  std::unique_ptr<std::atomic<NodeState>[]> state_;
  std::unique_ptr<uint32_t[]> labels_;
  std::unique_ptr<std::atomic<int32_t>[]> in_deg_;
  std::unique_ptr<std::atomic<int32_t>[]> dead_in_;
  std::atomic<uint32_t> next_slot_{0};
  // label -> slot; written once per label before the node is published.
  std::unique_ptr<std::atomic<NodeId>[]> label_slot_;
  uint32_t label_capacity_ = 0;

  friend class IndexTestPeer;

 public:
  // Label capacity must cover every label that will ever be inserted.
  void reserve_labels(uint32_t max_label_plus_one);
  uint32_t label_capacity() const { return label_capacity_; }
  RWSpinLock& lock_of(NodeId id) const { return locks_[id]; }
};

// ---- RobustPrune / EdgeTrim (prune.cpp) -----------------------------------

// FreshDiskANN Alg. 3: RobustPrune(p, V, alpha, R). `cand` should already
// include N_out(p) if the caller wants line 1's union. p itself and
// duplicates are removed; tombstoned candidates are kept, as in the paper
// (callers filter them where the algorithm says so). Distances follow the
// paper's unsquared rule alpha·d(p*,p') <= d(p,p'), evaluated on squared
// distances as alpha²·d² <= d².
void robust_prune(const Index& idx, NodeId p, const std::vector<NodeId>& cand, float alpha, uint32_t R,
                  std::vector<NodeId>& out, PruneScratch& s);
// Same, for a point given by its vector rather than a slot.
void robust_prune_vec(const Index& idx, const float* xp, NodeId p, const std::vector<NodeId>& cand, float alpha,
                      uint32_t R, std::vector<NodeId>& out, PruneScratch& s);
// Wolverine §2.1 EdgeTrim(p, C, theta): alpha = 1 with strict '<' occlusion.
void edge_trim(const Index& idx, NodeId p, const std::vector<NodeId>& cand, uint32_t theta, std::vector<NodeId>& out,
               PruneScratch& s);

// ---- template implementation ---------------------------------------------

template <class F>
bool Index::update_list(NodeId u, std::vector<NodeId>& list, F&& f) {
  ExclusiveGuard g(locks_[u]);
  const uint32_t* a = adj(u);
  thread_local std::vector<NodeId> old_list;
  old_list.assign(a + 1, a + 1 + a[0]);
  list = old_list;
  const NodeState su = state(u);
  if (!f(su, list)) return false;
  write_list_and_counters(u, su, old_list, list);
  return true;
}

}  // namespace bgr
