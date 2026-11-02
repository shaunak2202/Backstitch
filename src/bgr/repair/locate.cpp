#include "bgr/repair/locate.h"

#include <algorithm>

namespace bgr {

void locate_in_neighbors(const Index& idx, NodeId d, LocateMode mode, uint32_t L_d, SearchScratch& s,
                         std::vector<NodeId>& out) {
  out.clear();
  thread_local std::vector<NodeId> nb;
  auto points_to_d = [&](NodeId u) {
    if (u == d || idx.state(u) != NodeState::Live) return false;  // tombstoned lists are frozen
    idx.copy_neighbors(u, nb);
    return std::find(nb.begin(), nb.end(), d) != nb.end();
  };
  if (mode == LocateMode::Exact) {
    const uint32_t n = idx.size();
    for (NodeId u = 0; u < n; ++u)
      if (points_to_d(u)) out.push_back(u);
    return;
  }
  idx.greedy_search(idx.vec(d), L_d, s);  // line 1: [L, V] <- GreedySearch(G, x_d, L_d)
  for (NodeId u : s.expanded)             // line 3: N'_in(d) <- {u in V | d in N_out(u)}
    if (points_to_d(u)) out.push_back(u);
}

}  // namespace bgr
