#include "bgr/repair/repairer.h"

#include <limits>
#include <memory>
#include <stdexcept>

namespace bgr {

RouterPolicy parse_policy(const std::string& s) {
  if (s == "cheap_only") return RouterPolicy::CheapOnly;
  if (s == "careful_only") return RouterPolicy::CarefulOnly;
  if (s == "routed") return RouterPolicy::Routed;
  throw std::invalid_argument("unknown router policy: " + s);
}

std::string to_string(RouterPolicy p) {
  switch (p) {
    case RouterPolicy::CheapOnly: return "cheap_only";
    case RouterPolicy::CarefulOnly: return "careful_only";
    case RouterPolicy::Routed: return "routed";
  }
  return "?";
}

std::string to_string(Fix f) {
  switch (f) {
    case Fix::None: return "none";
    case Fix::Cheap: return "cheap";
    case Fix::Careful: return "careful";
  }
  return "?";
}

Repairer::Repairer(Index& idx, const RepairConfig& cfg)
    : idx_(idx), cfg_(cfg), tau_risk_(cfg.tau_risk ? cfg.tau_risk : idx.params().R / 8) {}

int32_t Repairer::risk(NodeId d) const {
  thread_local std::vector<NodeId> outs;
  idx_.copy_neighbors(d, outs);
  int32_t r = std::numeric_limits<int32_t>::max();
  for (NodeId w : outs)
    if (idx_.state(w) == NodeState::Live) r = std::min(r, idx_.live_in_degree(w));
  return r;
}

Fix Repairer::route(int32_t r) const {
  switch (cfg_.policy) {
    case RouterPolicy::CheapOnly: return Fix::Cheap;
    case RouterPolicy::CarefulOnly: return Fix::Careful;
    case RouterPolicy::Routed: return r <= static_cast<int32_t>(tau_risk_) ? Fix::Careful : Fix::Cheap;
  }
  return Fix::Cheap;
}

RepairOutcome Repairer::repair(const RepairJob& job) {
  RepairOutcome out;
  out.start_ns = now_ns();
  const NodeId d = job.node;
  if (d == kStartNode || d >= idx_.size() || idx_.state(d) != NodeState::Deleted) {
    out.duration_ns = now_ns() - out.start_ns;
    return out;  // not a pending delete (already repaired, or never deleted)
  }
  // Per-thread scratch, recreated if the index was replaced by a larger one.
  thread_local std::unique_ptr<SearchScratch> ss;
  thread_local PruneScratch ps;
  thread_local std::vector<NodeId> in_nbrs;
  if (!ss || ss->tag.size() < idx_.capacity()) ss = std::make_unique<SearchScratch>(idx_.capacity());

  // 1. Locate (CONDA Alg. 4 lines 1-3).
  locate_in_neighbors(idx_, d, cfg_.locate, cfg_.L_d, *ss, in_nbrs);
  out.in_found = static_cast<uint32_t>(in_nbrs.size());
  // 2. Route.
  out.risk = risk(d);
  out.fix = route(out.risk);
  // 3/4. Fix.
  if (out.fix == Fix::Cheap) {
    for (NodeId u : in_nbrs) salc_repair_node(idx_, u, cfg_.salc, out, ps);  // Greator Alg. 2
  } else {
    wolverine_pp(idx_, d, in_nbrs, cfg_.wolverine, out, ps);  // Wolverine++ §4.4
  }
  // 5. Bypassed: Deleted -> Repaired, and Detached once nothing points to d.
  idx_.mark_repaired(d);
  out.duration_ns = now_ns() - out.start_ns;
  return out;
}

}  // namespace bgr
