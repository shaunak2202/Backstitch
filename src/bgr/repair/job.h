#pragma once
#include <cstdint>

#include "bgr/common.h"

namespace bgr {

enum class Lane : uint8_t { Urgent = 0, Deferred = 1 };
enum class Fix : uint8_t { None = 0, Cheap = 1, Careful = 2 };

// The unit of work that crosses the Part A / Part B boundary (docs/design.md §6).
struct RepairJob {
  NodeId node = kInvalidId;  // internal id of the deleted node d
  uint32_t round = 0;        // round in which d was deleted
  uint64_t enqueue_ns = 0;   // when the trigger released it
  Lane lane = Lane::Urgent;
};

// Returned for logging only; never changes behavior.
struct RepairOutcome {
  Fix fix = Fix::None;
  int32_t risk = 0;            // min live in-degree over live out-neighbors at job time
  uint32_t in_found = 0;       // |N'_in(d)| from the locate step
  uint32_t salc_light = 0;     // in-neighbors repaired by SALC's light path
  uint32_t salc_heavy = 0;     // ... by the heavy (prune) path
  uint32_t retries = 0;        // optimistic-commit retries (ADR-007)
  uint32_t prunes = 0;         // RobustPrune calls triggered by added edges
  uint32_t edges_added = 0;    // Wolverine++ in-edges added
  uint32_t outs_repaired = 0;  // out-neighbors that received in-edges
  uint32_t outs_skipped = 0;   // out-neighbors with an empty candidate region
  uint64_t start_ns = 0;
  uint64_t duration_ns = 0;
};

}  // namespace bgr
