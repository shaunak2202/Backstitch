#pragma once
#include <cstdint>
#include <string>

#include "bgr/index.h"
#include "bgr/repair/job.h"
#include "bgr/repair/locate.h"
#include "bgr/repair/salc.h"
#include "bgr/repair/wolverine.h"

namespace bgr {

enum class RouterPolicy : uint8_t { CheapOnly, CarefulOnly, Routed };

struct RepairConfig {
  LocateMode locate = LocateMode::Local;
  uint32_t L_d = 128;         // CONDA §5.1.3
  SalcParams salc;            // T = 2
  WolverineParams wolverine;  // delta_in = 32, C_s = 64
  RouterPolicy policy = RouterPolicy::Routed;
  // A delete is "at risk" when some live out-neighbor has live in-degree
  // <= tau_risk. 0 means R/8 (CONDA §3.2.2 antihub threshold).
  uint32_t tau_risk = 0;
};

RouterPolicy parse_policy(const std::string& s);
std::string to_string(RouterPolicy p);
std::string to_string(Fix f);

// The one interface between the pipeline (Part B) and the repair code
// (docs/design.md §6). Thread-safe: any number of threads may call repair()
// concurrently, including for different deleted nodes that share neighbors.
class Repairer {
 public:
  Repairer(Index& idx, const RepairConfig& cfg);
  RepairOutcome repair(const RepairJob& job);
  // min over live w in N_out(d) of live_in(w); INT32_MAX if there is none.
  int32_t risk(NodeId d) const;
  Fix route(int32_t risk) const;
  const RepairConfig& config() const { return cfg_; }
  uint32_t tau_risk() const { return tau_risk_; }

 private:
  Index& idx_;
  RepairConfig cfg_;
  uint32_t tau_risk_;
};

}  // namespace bgr
