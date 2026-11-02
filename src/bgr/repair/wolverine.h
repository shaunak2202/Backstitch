#pragma once
#include <vector>

#include "bgr/index.h"
#include "bgr/repair/job.h"

namespace bgr {

struct WolverineParams {
  uint32_t delta_in = 32;  // Wolverine §5.1: new in-neighbors per out-neighbor
  uint32_t C_s = 64;       // candidate set size, 2 * delta_in in §5.1
};

// Wolverine++ (§4.3-4.4) for deleted node d whose in-neighbors are `in_nbrs`:
//  1. remove the in-edges (u -> d) without compensation;
//  2. for each live p_out in N_out(d), collect candidates in CR(d, p_out) by
//     expanding from {u in N_out(d) | d(u,p_out) < d(d,p_out)}, pick up to
//     delta_in with EdgeTrim, and add the edges (v -> p_out).
// d's own out-edges are kept; the caller detaches d when nothing points to it.
void wolverine_pp(Index& idx, NodeId d, const std::vector<NodeId>& in_nbrs, const WolverineParams& wp,
                  RepairOutcome& out, PruneScratch& ps);

// x in CR(p, p_out) (Wolverine §4.3), on squared distances:
//   d(x,p) > d(p,p_out) ∧ d(x,p_out) < d(p,p_out) ∧ d²(x,p_out) + d²(p,p_out) > d²(x,p)
inline bool in_candidate_region(float dx_p, float dx_pout, float dp_pout) {
  return dx_p > dp_pout && dx_pout < dp_pout && dx_pout + dp_pout > dx_p;
}

}  // namespace bgr
