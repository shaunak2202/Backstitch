#pragma once
#include <vector>

#include "bgr/index.h"
#include "bgr/repair/job.h"

namespace bgr {

struct SalcParams {
  uint32_t T = 2;  // Greator §5.1: deleted-neighbor threshold (default 2)
};

// Greator SALC (Alg. 2, §5.1) applied to one affected node p. LD is every
// tombstoned node at the time of the call. Light path (|D| < T): fill free
// slots with each deleted neighbor's closest survivors, no pruning. Heavy path
// (|D| >= T): FreshDiskANN Alg. 4 body (union of survivors, RobustPrune to R).
// Uses snapshot-then-commit so at most one node lock is held (ADR-007).
void salc_repair_node(Index& idx, NodeId p, const SalcParams& sp, RepairOutcome& out, PruneScratch& ps);

}  // namespace bgr
