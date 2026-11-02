#include <algorithm>

#include "bgr/index.h"

namespace bgr {

namespace {

// Shared body of RobustPrune (FreshDiskANN Alg. 3) and EdgeTrim (Wolverine §2.1).
//   RobustPrune: remove p' when  alpha·d(p*,p') <= d(p,p')
//   EdgeTrim:    remove p' when        d(p*,p') <  d(p,p')   (strict, alpha = 1)
// Distances are squared, so alpha is squared to keep the paper's rule.
void prune_impl(const Index& idx, const float* xp, NodeId p, const std::vector<NodeId>& cand,
                float alpha, uint32_t R, bool strict, std::vector<NodeId>& out, PruneScratch& s) {
  const uint32_t dim = idx.dim();
  s.cand.clear();
  for (NodeId c : cand) {
    if (c == p) continue;  // line 1: V <- (V ∪ N_out(p)) \ {p}
    s.cand.push_back({l2sq(xp, idx.vec(c), dim), c});
  }
  std::sort(s.cand.begin(), s.cand.end(), [](const PruneScratch::Cand& a, const PruneScratch::Cand& b) {
    return a.dist < b.dist || (a.dist == b.dist && a.id < b.id);
  });
  s.cand.erase(std::unique(s.cand.begin(), s.cand.end(),
                           [](const PruneScratch::Cand& a, const PruneScratch::Cand& b) { return a.id == b.id; }),
               s.cand.end());
  const size_t n = s.cand.size();
  s.removed.assign(n, 0);
  out.clear();
  const float a2 = alpha * alpha;
  for (size_t i = 0; i < n; ++i) {
    if (s.removed[i]) continue;
    const NodeId pstar = s.cand[i].id;  // argmin over the remaining V
    out.push_back(pstar);
    if (out.size() == R) break;
    const float* xs = idx.vec(pstar);
    for (size_t j = i + 1; j < n; ++j) {
      if (s.removed[j]) continue;
      const float dsj = l2sq(xs, idx.vec(s.cand[j].id), dim);
      const bool occluded = strict ? (dsj < s.cand[j].dist) : (a2 * dsj <= s.cand[j].dist);
      if (occluded) s.removed[j] = 1;
    }
  }
}

}  // namespace

void robust_prune_vec(const Index& idx, const float* xp, NodeId p, const std::vector<NodeId>& cand,
                      float alpha, uint32_t R, std::vector<NodeId>& out, PruneScratch& s) {
  prune_impl(idx, xp, p, cand, alpha, R, false, out, s);
}

void robust_prune(const Index& idx, NodeId p, const std::vector<NodeId>& cand, float alpha, uint32_t R,
                  std::vector<NodeId>& out, PruneScratch& s) {
  prune_impl(idx, idx.vec(p), p, cand, alpha, R, false, out, s);
}

void edge_trim(const Index& idx, NodeId p, const std::vector<NodeId>& cand, uint32_t theta,
               std::vector<NodeId>& out, PruneScratch& s) {
  prune_impl(idx, idx.vec(p), p, cand, 1.0f, theta, true, out, s);
}

}  // namespace bgr
