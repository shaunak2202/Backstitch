#include "bgr/repair/salc.h"

#include <algorithm>
#include <unordered_map>

namespace bgr {

namespace {

bool contains(const std::vector<NodeId>& v, NodeId x) {
  return std::find(v.begin(), v.end(), x) != v.end();
}

}  // namespace

void salc_repair_node(Index& idx, NodeId p, const SalcParams& sp, RepairOutcome& out, PruneScratch& ps) {
  const uint32_t R = idx.params().R;
  thread_local std::vector<NodeId> cur, C, S, list, pruned;
  thread_local std::vector<NodeId> D;
  thread_local std::unordered_map<NodeId, std::vector<NodeId>> snaps;

  for (uint32_t attempt = 0;; ++attempt) {
    if (idx.state(p) != NodeState::Live) return;
    idx.copy_neighbors(p, cur);
    // Alg. 2 line 2: D <- N_out(p) ∩ LD;  line 3: C <- N_out(p) \ D
    D.clear();
    C.clear();
    for (NodeId v : cur) (is_tombstoned(idx.state(v)) ? D : C).push_back(v);
    if (D.empty()) return;  // nothing to do (already repaired by another job)

    // Snapshot the lists of deleted neighbors. They are frozen until the node
    // is Detached, which needs in-degree 0, and p still points to them, so a
    // snapshot stays valid across retries.
    for (NodeId v : D)
      if (!snaps.count(v)) idx.copy_neighbors(v, snaps[v]);

    bool heavy = false;
    if (D.size() < sp.T) {
      // Light repair, lines 5-11.
      const uint32_t deg = static_cast<uint32_t>(cur.size());                           // |N_out(p)| before removal
      const int64_t slot = static_cast<int64_t>(R) - static_cast<int64_t>(C.size());    // line 5
      const uint32_t k_slot = static_cast<uint32_t>(std::max<int64_t>(slot / deg, 1));  // line 6
      for (NodeId v : D) {                                                              // line 7
        // line 8: S <- N_out(v) \ LD. We also skip p and nodes already in C so
        // that each of the k_slot compensations is a new edge (ADR-011).
        S.clear();
        for (NodeId w : snaps[v])
          if (w != p && !is_tombstoned(idx.state(w)) && !contains(C, w)) S.push_back(w);
        // line 9: sort S by distance to v
        const float* xv = idx.vec(v);
        std::sort(S.begin(), S.end(), [&](NodeId a, NodeId b) {
          const float da = l2sq(xv, idx.vec(a), idx.dim()), db = l2sq(xv, idx.vec(b), idx.dim());
          return da < db || (da == db && a < b);
        });
        // line 10: C <- C ∪ top-k_slot(S)
        for (uint32_t i = 0; i < k_slot && i < S.size(); ++i) C.push_back(S[i]);
      }
    } else {
      // Heavy repair, lines 13-18 (FreshDiskANN Alg. 4 body).
      heavy = true;
      for (NodeId v : D)
        for (NodeId w : snaps[v])
          if (w != p && !is_tombstoned(idx.state(w)) && !contains(C, w)) C.push_back(w);
      if (C.size() > R) {
        robust_prune(idx, p, C, idx.params().alpha, R, pruned, ps);  // line 16
        C = pruned;
        ++out.prunes;
      }
    }

    // Commit if N_out(p) is unchanged since the snapshot; otherwise retry.
    bool stale = false;
    idx.update_list(p, list, [&](NodeState st, std::vector<NodeId>& l) {
      if (st != NodeState::Live) return false;
      if (l != cur) {
        stale = true;
        return false;
      }
      l = C;  // line 11 / 16 / 18: N_out(p) <- C
      return true;
    });
    if (!stale) {
      if (idx.state(p) == NodeState::Live) (heavy ? out.salc_heavy : out.salc_light)++;
      // Removing p's edges to already-repaired nodes may leave them unreferenced.
      for (NodeId v : D) idx.detach_if_unreferenced(v);
      break;
    }
    ++out.retries;
    if (attempt > 64) break;  // pathological contention; leave p for a later job
  }
  snaps.clear();
}

}  // namespace bgr
