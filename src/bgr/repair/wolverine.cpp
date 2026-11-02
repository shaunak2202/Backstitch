#include "bgr/repair/wolverine.h"

#include <algorithm>

namespace bgr {

void wolverine_pp(Index& idx, NodeId d, const std::vector<NodeId>& in_nbrs, const WolverineParams& wp,
                  RepairOutcome& out, PruneScratch& ps) {
  const uint32_t dim = idx.dim();
  thread_local std::vector<NodeId> list, outs, C, nb, V;

  // Step 1 (§4.2, kept by §4.4): "delete the in-edges and retain the out-edges of p".
  for (NodeId u : in_nbrs) {
    idx.update_list(u, list, [&](NodeState su, std::vector<NodeId>& l) {
      if (su != NodeState::Live) return false;
      auto it = std::find(l.begin(), l.end(), d);
      if (it == l.end()) return false;
      l.erase(it);
      return true;
    });
  }

  // Step 2: for each p_out in N_out(p). d's list is frozen while it is tombstoned.
  idx.copy_neighbors(d, outs);
  const float* xd = idx.vec(d);
  for (NodeId pout : outs) {
    if (idx.state(pout) != NodeState::Live) continue;  // a deleted out-neighbor needs no in-edges
    const float* xo = idx.vec(pout);
    const float dpo = l2sq(xd, xo, dim);
    // Initialization: nodes of N_out(p) closer to p_out than p is ("at least
    // p_out itself"). Deleted nodes are not useful in-neighbors (ADR-008).
    C.clear();
    bool found_cr = false;
    for (NodeId u : outs) {
      if (idx.state(u) != NodeState::Live) continue;
      const float du_o = l2sq(idx.vec(u), xo, dim);
      if (du_o < dpo) {
        C.push_back(u);
        if (in_candidate_region(l2sq(idx.vec(u), xd, dim), du_o, dpo)) found_cr = true;
      }
    }
    // Expansion: add out-neighbors of C that lie in CR(p, p_out), until |C| = C_s.
    for (size_t i = 0; i < C.size() && C.size() < wp.C_s; ++i) {
      idx.copy_neighbors(C[i], nb);
      for (NodeId x : nb) {
        if (C.size() >= wp.C_s) break;
        if (x == d || idx.state(x) != NodeState::Live) continue;
        if (std::find(C.begin(), C.end(), x) != C.end()) continue;
        const float* xx = idx.vec(x);
        if (in_candidate_region(l2sq(xx, xd, dim), l2sq(xx, xo, dim), dpo)) {
          C.push_back(x);
          found_cr = true;
        }
      }
    }
    // "When CR(p, p_out) contains no nodes, Wolverine++ does not add in-edges for p_out."
    if (!found_cr) {
      ++out.outs_skipped;
      continue;
    }
    // V <- EdgeTrim(p_out, C \ {p_out}, delta_in)
    C.erase(std::remove(C.begin(), C.end(), pout), C.end());
    edge_trim(idx, pout, C, wp.delta_in, V, ps);
    uint32_t added = 0;
    for (NodeId v : V) {
      // Add (v -> p_out); trim v when it overflows. Same code path as an
      // insert's reverse edge: prune with the index alpha above R' (ADR-008).
      const Index::EdgeAdd r = idx.add_reverse_edge(v, pout, ps);
      if (r.pruned) ++out.prunes;
      if (r.added) ++added;
    }
    out.edges_added += added;
    if (added) ++out.outs_repaired;
  }
}

}  // namespace bgr
