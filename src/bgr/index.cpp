#include "bgr/index.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <stdexcept>
#include <thread>

namespace bgr {

Index::Index(const IndexParams& p) : p_(p), stride_(1 + p.R_relaxed) {
  if (p_.dim == 0 || p_.capacity == 0) throw std::invalid_argument("Index: dim and capacity must be > 0");
  if (p_.R_relaxed < p_.R) throw std::invalid_argument("Index: R' must be >= R");
  const size_t cap = p_.capacity;
  vectors_.reset(new float[cap * p_.dim]());
  adj_.reset(new uint32_t[cap * stride_]());
  locks_.reset(new RWSpinLock[cap]);
  state_.reset(new std::atomic<NodeState>[cap]);
  labels_.reset(new uint32_t[cap]);
  in_deg_.reset(new std::atomic<int32_t>[cap]);
  dead_in_.reset(new std::atomic<int32_t>[cap]);
  for (size_t i = 0; i < cap; ++i) {
    state_[i].store(NodeState::Empty, std::memory_order_relaxed);
    labels_[i] = kNoLabel;
    in_deg_[i].store(0, std::memory_order_relaxed);
    dead_in_[i].store(0, std::memory_order_relaxed);
  }
}

void Index::reserve_labels(uint32_t n) {
  if (n <= label_capacity_) return;
  std::unique_ptr<std::atomic<NodeId>[]> fresh(new std::atomic<NodeId>[n]);
  for (uint32_t i = 0; i < n; ++i)
    fresh[i].store(i < label_capacity_ ? label_slot_[i].load(std::memory_order_relaxed) : kInvalidId,
                   std::memory_order_relaxed);
  label_slot_ = std::move(fresh);
  label_capacity_ = n;
}

NodeId Index::slot_of_label(uint32_t label) const {
  if (label >= label_capacity_) return kInvalidId;
  return label_slot_[label].load(std::memory_order_acquire);
}

NodeId Index::allocate_slot(uint32_t label, const float* x) {
  const NodeId id = next_slot_.fetch_add(1, std::memory_order_acq_rel);
  if (id >= p_.capacity) {
    std::fprintf(stderr, "Index: capacity %u exceeded\n", p_.capacity);
    std::abort();
  }
  std::memcpy(vectors_.get() + static_cast<size_t>(id) * p_.dim, x, sizeof(float) * p_.dim);
  labels_[id] = label;
  if (label != kNoLabel) {
    if (label >= label_capacity_) {
      std::fprintf(stderr, "Index: label %u >= label capacity %u\n", label, label_capacity_);
      std::abort();
    }
    label_slot_[label].store(id, std::memory_order_release);
  }
  // Live before linking is safe: nothing can reach the node until some list
  // contains it, and lists are written under locks after this store.
  state_[id].store(NodeState::Live, std::memory_order_seq_cst);
  return id;
}

void Index::copy_neighbors(NodeId id, std::vector<NodeId>& out) const {
  SharedGuard g(locks_[id]);
  const uint32_t* a = adj(id);
  out.assign(a + 1, a + 1 + a[0]);
}

// ---- searches ---------------------------------------------------------------

void Index::greedy_search(const float* q, uint32_t L, SearchScratch& s, SearchStats* st) const {
  // FreshDiskANN Alg. 1. Tombstoned nodes stay in L and V: they are still
  // used for routing until repair bypasses them (rule 4).
  s.next_epoch();
  s.pool.reset(L);
  s.expanded.clear();
  s.tag[kStartNode] = s.epoch;
  s.pool.insert(kStartNode, l2sq(q, vec(kStartNode), p_.dim));
  uint32_t cmps = 1, tomb = 0;
  while (s.pool.has_unexpanded()) {
    const CandidateList::Entry e = s.pool.pop_closest_unexpanded();  // p* <- argmin L \ V
    s.expanded.push_back(e.id);                                    // V <- V ∪ {p*}
    if (is_tombstoned(state(e.id))) ++tomb;
    copy_neighbors(e.id, s.nbrs);                                  // L <- L ∪ N_out(p*)
    for (NodeId n : s.nbrs) {
      if (s.tag[n] != s.epoch) prefetch(vec(n));
    }
    for (NodeId n : s.nbrs) {
      if (s.tag[n] == s.epoch) continue;
      s.tag[n] = s.epoch;
      s.pool.insert(n, l2sq(q, vec(n), p_.dim));  // keeps the L closest
      ++cmps;
    }
  }
  if (st) {
    st->hops = static_cast<uint32_t>(s.expanded.size());
    st->dist_cmps = cmps;
    st->tombstoned_expanded = tomb;
  }
}

void Index::search(const float* q, uint32_t k, uint32_t L, SearchScratch& s, std::vector<uint32_t>& out,
                   SearchStats* st) const {
  greedy_search(q, std::max(L, k), s, st);
  out.clear();
  for (uint32_t i = 0; i < s.pool.size() && out.size() < k; ++i) {
    const NodeId id = s.pool[i].id;
    if (id == kStartNode || state(id) != NodeState::Live) continue;  // hidden immediately
    out.push_back(labels_[id]);
  }
}

// ---- the single adjacency write path ------------------------------------------

void Index::write_list_and_counters(NodeId u, NodeState su, const std::vector<NodeId>& old_list,
                                    std::vector<NodeId>& new_list) {
  thread_local std::vector<NodeId> old_sorted, kept_sorted;
  old_sorted = old_list;
  std::sort(old_sorted.begin(), old_sorted.end());
  auto in_old = [&](NodeId w) { return std::binary_search(old_sorted.begin(), old_sorted.end(), w); };

  // Drop self loops and out-of-range ids, then duplicates (keeping the first
  // occurrence). The duplicate scan is sort-based; the quadratic fallback only
  // runs when a duplicate actually exists.
  size_t m = 0;
  for (NodeId w : new_list)
    if (w != u && w < p_.capacity) new_list[m++] = w;
  new_list.resize(m);
  kept_sorted = new_list;
  std::sort(kept_sorted.begin(), kept_sorted.end());
  if (std::adjacent_find(kept_sorted.begin(), kept_sorted.end()) != kept_sorted.end()) {
    m = 0;
    for (size_t i = 0; i < new_list.size(); ++i)
      if (std::find(new_list.begin(), new_list.begin() + static_cast<std::ptrdiff_t>(m), new_list[i]) ==
          new_list.begin() + static_cast<std::ptrdiff_t>(m))
        new_list[m++] = new_list[i];
    new_list.resize(m);
  }

  // No *new* edge may point at a node that is not live (rule 4). The counter
  // increment comes before the state check, both seq_cst, so a concurrent
  // detach_if_unreferenced either sees the new in-edge or this thread sees the
  // tombstone (a Dekker-style handshake).
  m = 0;
  for (NodeId w : new_list) {
    if (!in_old(w)) {
      in_deg_[w].fetch_add(1, std::memory_order_seq_cst);
      if (state_[w].load(std::memory_order_seq_cst) != NodeState::Live) {
        in_deg_[w].fetch_sub(1, std::memory_order_seq_cst);
        continue;
      }
      if (is_tombstoned(su)) dead_in_[w].fetch_add(1, std::memory_order_relaxed);
    }
    new_list[m++] = w;
  }
  new_list.resize(m);
  if (new_list.size() > p_.R_relaxed) {
    std::fprintf(stderr, "Index: list of %u has %zu > R'=%u entries\n", u, new_list.size(), p_.R_relaxed);
    std::abort();
  }
  // Removed targets.
  kept_sorted = new_list;
  std::sort(kept_sorted.begin(), kept_sorted.end());
  for (NodeId w : old_list) {
    if (!std::binary_search(kept_sorted.begin(), kept_sorted.end(), w)) {
      in_deg_[w].fetch_sub(1, std::memory_order_seq_cst);
      if (is_tombstoned(su)) dead_in_[w].fetch_sub(1, std::memory_order_relaxed);
    }
  }
  uint32_t* a = adj(u);
  a[0] = static_cast<uint32_t>(new_list.size());
  std::copy(new_list.begin(), new_list.end(), a + 1);
}

Index::EdgeAdd Index::add_reverse_edge(NodeId j, NodeId p, PruneScratch& ps) {
  EdgeAdd r;
  thread_local std::vector<NodeId> list, out;
  update_list(j, list, [&](NodeState sj, std::vector<NodeId>& l) {
    if (sj != NodeState::Live) return false;  // never edit a tombstoned node's list
    if (std::find(l.begin(), l.end(), p) != l.end()) return false;
    l.push_back(p);
    if (l.size() <= p_.R_relaxed) {  // Greator §6: relaxed limit R'
      r.added = true;
      return true;
    }
    // FreshDiskANN Alg. 2: N_out(j) <- RobustPrune(j, N_out(j) ∪ {p}, alpha, R)
    robust_prune(*this, j, l, p_.alpha, p_.R, out, ps);
    l = out;
    r.pruned = true;
    r.added = std::find(l.begin(), l.end(), p) != l.end();
    return true;
  });
  return r;
}

// ---- insert, delete, repair bookkeeping ---------------------------------------

void Index::link_new_node(NodeId p, SearchScratch& s, PruneScratch& ps, float alpha) {
  // FreshDiskANN Alg. 2 lines: [L, V] <- GreedySearch(s, p, 1, L);
  // N_out(p) <- RobustPrune(p, V, alpha, R); then reverse edges.
  greedy_search(vec(p), p_.L_build, s);
  thread_local std::vector<NodeId> cand, pruned, list;
  cand.clear();
  for (NodeId v : s.expanded) {
    if (v != p && state(v) == NodeState::Live) cand.push_back(v);  // never pick a deleted node
  }
  {
    thread_local std::vector<NodeId> cur;
    copy_neighbors(p, cur);  // RobustPrune line 1: V ∪ N_out(p) (non-empty only during build)
    for (NodeId v : cur)
      if (state(v) == NodeState::Live) cand.push_back(v);
  }
  robust_prune(*this, p, cand, alpha, p_.R, pruned, ps);
  update_list(p, list, [&](NodeState, std::vector<NodeId>& l) {
    l = pruned;  // write path drops anything deleted since the search
    return true;
  });
  for (NodeId j : list) add_reverse_edge(j, p, ps);
}

NodeId Index::insert(uint32_t label, const float* x, SearchScratch& s, PruneScratch& ps) {
  const NodeId p = allocate_slot(label, x);
  link_new_node(p, s, ps, p_.alpha);
  return p;
}

bool Index::mark_deleted(NodeId id) {
  if (id == kStartNode || id >= size()) return false;
  ExclusiveGuard g(locks_[id]);
  if (state(id) != NodeState::Live) return false;
  state_[id].store(NodeState::Deleted, std::memory_order_seq_cst);
  const uint32_t* a = adj(id);
  for (uint32_t i = 0; i < a[0]; ++i) dead_in_[a[1 + i]].fetch_add(1, std::memory_order_relaxed);
  return true;
}

void Index::mark_repaired(NodeId d) {
  NodeState expected = NodeState::Deleted;
  state_[d].compare_exchange_strong(expected, NodeState::Repaired, std::memory_order_seq_cst);
  detach_if_unreferenced(d);
}

bool Index::detach_if_unreferenced(NodeId d) {
  if (state(d) != NodeState::Repaired || in_deg_[d].load(std::memory_order_seq_cst) != 0) return false;
  thread_local std::vector<NodeId> list;
  return update_list(d, list, [&](NodeState sd, std::vector<NodeId>& l) {
    if (sd != NodeState::Repaired || in_deg_[d].load(std::memory_order_seq_cst) != 0) return false;
    l.clear();  // counters: in_deg-- and dead_in-- for each former target
    state_[d].store(NodeState::Detached, std::memory_order_seq_cst);
    return true;
  });
}

// ---- static build -------------------------------------------------------------

void Index::build(const float* data, const uint32_t* labels, uint32_t n, uint32_t threads, uint64_t seed) {
  if (size() != 0) throw std::logic_error("build on a non-empty index");
  if (n + 1 > p_.capacity) throw std::invalid_argument("build: capacity too small");
  if (threads == 0) threads = 1;
  uint32_t max_label = 0;
  for (uint32_t i = 0; i < n; ++i) max_label = std::max(max_label, labels[i]);
  reserve_labels(max_label + 1);

  // Medoid: the data point closest to the centroid.
  std::vector<double> centroid(p_.dim, 0.0);
  for (uint32_t i = 0; i < n; ++i)
    for (uint32_t j = 0; j < p_.dim; ++j) centroid[j] += data[static_cast<size_t>(i) * p_.dim + j];
  std::vector<float> c(p_.dim);
  for (uint32_t j = 0; j < p_.dim; ++j) c[j] = static_cast<float>(centroid[j] / n);
  uint32_t medoid = 0;
  float best = l2sq(c.data(), data, p_.dim);
  for (uint32_t i = 1; i < n; ++i) {
    const float d = l2sq(c.data(), data + static_cast<size_t>(i) * p_.dim, p_.dim);
    if (d < best) best = d, medoid = i;
  }

  // Slot 0: frozen start node (ADR-005). Slots 1..n: the data rows.
  allocate_slot(kNoLabel, data + static_cast<size_t>(medoid) * p_.dim);
  for (uint32_t i = 0; i < n; ++i) allocate_slot(labels[i], data + static_cast<size_t>(i) * p_.dim);
  const uint32_t total = n + 1;

  auto parallel_for = [&](uint32_t count, auto&& body) {
    std::atomic<uint32_t> next{0};
    std::vector<std::thread> pool;
    for (uint32_t t = 0; t < threads; ++t) {
      pool.emplace_back([&, t] {
        for (;;) {
          const uint32_t begin = next.fetch_add(64);
          if (begin >= count) break;
          const uint32_t end = std::min(count, begin + 64);
          for (uint32_t i = begin; i < end; ++i) body(t, i);
        }
      });
    }
    for (auto& th : pool) th.join();
  };

  // Random R-regular start graph.
  const uint32_t r0 = std::min(p_.R, total - 1);
  parallel_for(total, [&](uint32_t, uint32_t i) {
    Rng rng(seed ^ (0x5bd1e995ULL * (i + 1)));
    uint32_t* a = adj(i);
    a[0] = 0;
    while (a[0] < r0) {
      const NodeId w = static_cast<NodeId>(rng.below(total));
      if (w == i || std::find(a + 1, a + 1 + a[0], w) != a + 1 + a[0]) continue;
      a[1 + a[0]++] = w;
    }
  });
  {
    std::vector<int32_t> indeg, dead;
    recount(indeg, dead);
    for (uint32_t i = 0; i < total; ++i) in_deg_[i].store(indeg[i], std::memory_order_relaxed);
  }

  // Refinement passes in a seeded random order: alpha = 1, then alpha.
  std::vector<NodeId> order(total);
  for (uint32_t i = 0; i < total; ++i) order[i] = i;
  Rng rng(seed);
  for (uint32_t i = total - 1; i > 0; --i) std::swap(order[i], order[rng.below(i + 1)]);
  std::vector<std::unique_ptr<SearchScratch>> ss;
  std::vector<std::unique_ptr<PruneScratch>> pss;
  for (uint32_t t = 0; t < threads; ++t) {
    ss.push_back(std::make_unique<SearchScratch>(p_.capacity));
    pss.push_back(std::make_unique<PruneScratch>());
  }
  for (uint32_t pass = 0; pass < p_.build_passes; ++pass) {
    const float alpha = (pass == 0 && p_.build_passes > 1) ? 1.0f : p_.alpha;
    parallel_for(total, [&](uint32_t t, uint32_t i) { link_new_node(order[i], *ss[t], *pss[t], alpha); });
  }
}

// ---- whole-graph checks ---------------------------------------------------------

void Index::recount(std::vector<int32_t>& in_deg, std::vector<int32_t>& dead_in) const {
  const uint32_t n = size();
  in_deg.assign(n, 0);
  dead_in.assign(n, 0);
  for (uint32_t u = 0; u < n; ++u) {
    const uint32_t* a = adj(u);
    const bool tomb = is_tombstoned(state(u));
    for (uint32_t i = 0; i < a[0]; ++i) {
      ++in_deg[a[1 + i]];
      if (tomb) ++dead_in[a[1 + i]];
    }
  }
}

InvariantReport Index::check_invariants(bool check_counters) const {
  InvariantReport r;
  const uint32_t n = size();
  char buf[256];
  if (n == 0) return r;
  if (state(kStartNode) != NodeState::Live) r.fail("start node is not live");
  if (degree_unlocked(kStartNode) == 0 && n > 1) r.fail("start node has no out-edges");
  for (uint32_t u = 0; u < n; ++u) {
    const NodeState su = state(u);
    const uint32_t* a = adj(u);
    ++r.nodes_checked;
    if (su == NodeState::Empty) {
      if (a[0] != 0) r.fail("empty slot has edges");
      continue;
    }
    if (a[0] > p_.R_relaxed) {
      std::snprintf(buf, sizeof buf, "node %u out-degree %u > R'=%u", u, a[0], p_.R_relaxed);
      r.fail(buf);
    }
    if (su == NodeState::Detached && a[0] != 0) r.fail("detached node has edges");
    for (uint32_t i = 0; i < a[0]; ++i) {
      const NodeId w = a[1 + i];
      ++r.edges;
      if (w == u) {
        std::snprintf(buf, sizeof buf, "self loop at %u", u);
        r.fail(buf);
      }
      if (w >= n || state(w) == NodeState::Empty) {
        std::snprintf(buf, sizeof buf, "edge %u->%u to an unallocated slot", u, w);
        r.fail(buf);
      } else if (state(w) == NodeState::Detached) {
        std::snprintf(buf, sizeof buf, "edge %u->%u to a detached node", u, w);
        r.fail(buf);
      }
      for (uint32_t j = i + 1; j < a[0]; ++j)
        if (a[1 + j] == w) {
          std::snprintf(buf, sizeof buf, "duplicate edge %u->%u", u, w);
          r.fail(buf);
        }
    }
  }
  if (check_counters) {
    std::vector<int32_t> indeg, dead;
    recount(indeg, dead);
    for (uint32_t u = 0; u < n; ++u) {
      if (indeg[u] != in_deg_[u].load() || dead[u] != dead_in_[u].load()) {
        std::snprintf(buf, sizeof buf, "counter mismatch at %u: in_deg %d vs %d, dead_in %d vs %d", u,
                      in_deg_[u].load(), indeg[u], dead_in_[u].load(), dead[u]);
        r.fail(buf);
        break;
      }
    }
  }
  return r;
}

uint64_t Index::count_unreachable_live() const {
  const uint32_t n = size();
  std::vector<uint8_t> seen(n, 0);
  std::deque<NodeId> q;
  std::vector<NodeId> nb;
  seen[kStartNode] = 1;
  q.push_back(kStartNode);
  while (!q.empty()) {
    const NodeId u = q.front();
    q.pop_front();
    copy_neighbors(u, nb);
    for (NodeId w : nb)
      if (w < n && !seen[w]) {
        seen[w] = 1;
        q.push_back(w);
      }
  }
  uint64_t unreachable = 0;
  for (uint32_t u = 1; u < n; ++u)
    if (state(u) == NodeState::Live && !seen[u]) ++unreachable;
  return unreachable;
}

std::vector<uint64_t> Index::live_in_degree_histogram() const {
  // Buckets 0..8R; the last bucket collects everything above.
  const uint32_t top = 8 * p_.R;
  std::vector<uint64_t> h(top + 1, 0);
  const uint32_t n = size();
  for (uint32_t u = 1; u < n; ++u) {
    if (state(u) != NodeState::Live) continue;
    const int32_t d = std::max(0, live_in_degree(u));
    ++h[std::min<uint32_t>(static_cast<uint32_t>(d), top)];
  }
  return h;
}

uint64_t Index::count_state(NodeState s) const {
  uint64_t c = 0;
  const uint32_t n = size();
  for (uint32_t u = 1; u < n; ++u)
    if (state(u) == s) ++c;
  return c;
}

std::vector<NodeId> Index::live_nodes() const {
  std::vector<NodeId> out;
  const uint32_t n = size();
  for (uint32_t u = 1; u < n; ++u)
    if (state(u) == NodeState::Live) out.push_back(u);
  return out;
}

// ---- persistence ---------------------------------------------------------------------

namespace {
constexpr char kMagic[8] = {'B', 'G', 'R', 'I', 'D', 'X', '0', '1'};
struct Header {
  char magic[8];
  uint32_t dim, capacity, size, R, R_relaxed, L_build, build_passes, label_capacity;
  float alpha;
};
void wr(FILE* f, const void* p, size_t n) {
  if (n && std::fwrite(p, 1, n, f) != n) throw std::runtime_error("index save: short write");
}
void rd(FILE* f, void* p, size_t n) {
  if (n && std::fread(p, 1, n, f) != n) throw std::runtime_error("index load: short read");
}
}  // namespace

void Index::save(const std::string& path) const {
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) throw std::runtime_error("cannot write " + path);
  Header h{};
  std::memcpy(h.magic, kMagic, 8);
  h.dim = p_.dim;
  h.capacity = p_.capacity;
  h.size = size();
  h.R = p_.R;
  h.R_relaxed = p_.R_relaxed;
  h.L_build = p_.L_build;
  h.build_passes = p_.build_passes;
  h.label_capacity = label_capacity_;
  h.alpha = p_.alpha;
  wr(f, &h, sizeof h);
  wr(f, vectors_.get(), sizeof(float) * h.size * p_.dim);
  wr(f, adj_.get(), sizeof(uint32_t) * h.size * stride_);
  std::vector<uint8_t> st(h.size);
  for (uint32_t i = 0; i < h.size; ++i) st[i] = static_cast<uint8_t>(state(i));
  wr(f, st.data(), st.size());
  wr(f, labels_.get(), sizeof(uint32_t) * h.size);
  std::fclose(f);
}

std::unique_ptr<Index> Index::load(const std::string& path, uint32_t capacity_override) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) throw std::runtime_error("cannot read " + path);
  Header h{};
  rd(f, &h, sizeof h);
  if (std::memcmp(h.magic, kMagic, 8) != 0) throw std::runtime_error("not a Backstitch index: " + path);
  IndexParams p;
  p.dim = h.dim;
  p.capacity = std::max(h.size, capacity_override ? capacity_override : h.capacity);
  p.R = h.R;
  p.R_relaxed = h.R_relaxed;
  p.L_build = h.L_build;
  p.build_passes = h.build_passes;
  p.alpha = h.alpha;
  auto idx = std::make_unique<Index>(p);
  rd(f, idx->vectors_.get(), sizeof(float) * h.size * p.dim);
  rd(f, idx->adj_.get(), sizeof(uint32_t) * h.size * idx->stride_);
  std::vector<uint8_t> st(h.size);
  rd(f, st.data(), st.size());
  rd(f, idx->labels_.get(), sizeof(uint32_t) * h.size);
  std::fclose(f);
  for (uint32_t i = 0; i < h.size; ++i) idx->state_[i].store(static_cast<NodeState>(st[i]));
  idx->next_slot_.store(h.size);
  idx->reserve_labels(h.label_capacity);
  for (uint32_t i = 0; i < h.size; ++i) {
    const uint32_t lab = idx->labels_[i];
    if (lab != kNoLabel && st[i] != static_cast<uint8_t>(NodeState::Empty)) {
      if (lab >= idx->label_capacity_) idx->reserve_labels(lab + 1);
      idx->label_slot_[lab].store(i);
    }
  }
  std::vector<int32_t> indeg, dead;
  idx->recount(indeg, dead);
  for (uint32_t i = 0; i < h.size; ++i) {
    idx->in_deg_[i].store(indeg[i]);
    idx->dead_in_[i].store(dead[i]);
  }
  return idx;
}

}  // namespace bgr
