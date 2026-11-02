#pragma once
#include <string>

#include "bgr/bench/config.h"

namespace bgr {

// Runs one experiment end to end and writes results/<name>/<timestamp>/:
//   config.json   resolved config            meta.json    seed, commit, flags, machine, threads
//   rounds.csv    one row per round          summary.json headline numbers
//   raw/search.bin   per-search records (see raw/FORMAT.md)
//   raw/updates.bin  per-update records
//   raw/repairs.csv  per-repair-job records
//   raw/indegree.csv live in-degree histogram per round
// Trace, per-round ground truth and the initial index are cached under
// data/ (keyed by their parameters) and computed before the timed phase.
struct RunResult {
  std::string dir;
  bool ok = false;
  std::string error;
};
RunResult run_experiment(const RunConfig& c);

// Cache paths (exposed for tools and tests).
std::string trace_cache_path(const RunConfig& c);
std::string gt_cache_path(const RunConfig& c);
std::string index_cache_path(const RunConfig& c);

}  // namespace bgr
