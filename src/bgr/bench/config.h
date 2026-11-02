#pragma once
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>

#include "bgr/bench/trace.h"
#include "bgr/index.h"
#include "bgr/pipeline/engine.h"

namespace bgr {

// One experiment run (configs/*.json). Every field has a default so configs
// only list what they change; the fully resolved config is saved with results.
struct RunConfig {
  std::string name = "run";
  std::string results_root;  // default: <repo>/results

  // Dataset
  std::string base, queries;
  uint32_t max_base = 0;           // 0 = whole file
  uint32_t recall_queries = 1000;  // query subset for the per-round recall probe

  // Workload trace (generated and cached under data/traces/ if missing)
  TraceParams trace;

  // Index
  IndexParams index;           // dim and capacity are filled in at run time
  uint32_t build_threads = 0;  // 0 = physical cores

  // Engine (version, trigger, workers, repair)
  EngineConfig engine;
  uint32_t rebuild_every = 10;  // rebuild version: rounds between rebuilds
  // If > 0, override backlog_limit / defer_limit as a fraction of the initial
  // index size, so one experiment file works at every dataset size.
  double backlog_frac = 0.0;
  double defer_frac = 0.0;

  // Foreground load
  uint32_t search_threads = 2;
  bool fixed_rate = true;  // false = closed loop at max rate
  double search_qps_per_thread = 500;
  uint32_t k = 10;
  uint32_t L_search = 64;
  double update_ops_per_sec = 2000;  // 0 = as fast as possible
  double settle_seconds = 0.0;       // pause between rounds (searches keep running)
  bool allow_oversubscribe = false;
  uint64_t seed = 42;
};

RunConfig parse_run_config(const nlohmann::json& j);
nlohmann::json to_json(const RunConfig& c);

}  // namespace bgr
