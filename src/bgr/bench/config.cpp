#include "bgr/bench/config.h"

namespace bgr {

namespace {
template <class T>
void get(const nlohmann::json& j, const char* key, T& out) {
  if (j.contains(key)) out = j.at(key).get<T>();
}
}  // namespace

RunConfig parse_run_config(const nlohmann::json& j) {
  RunConfig c;
  get(j, "name", c.name);
  get(j, "results_root", c.results_root);
  get(j, "seed", c.seed);
  if (j.contains("dataset")) {
    const auto& d = j["dataset"];
    get(d, "base", c.base);
    get(d, "queries", c.queries);
    get(d, "max_base", c.max_base);
    get(d, "recall_queries", c.recall_queries);
  }
  c.trace.seed = c.seed;
  if (j.contains("workload")) {
    const auto& w = j["workload"];
    if (w.contains("kind")) c.trace.workload = parse_workload(w["kind"].get<std::string>());
    get(w, "rounds", c.trace.rounds);
    get(w, "init_frac", c.trace.init_frac);
    get(w, "update_frac", c.trace.update_frac);
    get(w, "rho", c.trace.rho);
    get(w, "variant_file", c.trace.variant_file);
    get(w, "variant_map", c.trace.variant_map);
    get(w, "clusters", c.trace.clusters);
    get(w, "window_frac", c.trace.window_frac);
    get(w, "seed", c.trace.seed);
  }
  if (j.contains("index")) {
    const auto& x = j["index"];
    get(x, "R", c.index.R);
    c.index.R_relaxed = c.index.R + 1;
    get(x, "R_relaxed", c.index.R_relaxed);
    get(x, "L_build", c.index.L_build);
    get(x, "alpha", c.index.alpha);
    get(x, "build_passes", c.index.build_passes);
    get(x, "build_threads", c.build_threads);
  }
  if (j.contains("engine")) {
    const auto& e = j["engine"];
    if (e.contains("version")) c.engine.version = parse_version(e["version"].get<std::string>());
    if (e.contains("trigger")) c.engine.trigger = parse_trigger(e["trigger"].get<std::string>());
    get(e, "tau_trig", c.engine.tau_trig);
    get(e, "defer_limit", c.engine.defer_limit);
    get(e, "backlog_limit", c.engine.backlog_limit);
    get(e, "workers", c.engine.workers);
    get(e, "rebuild_every", c.rebuild_every);
    get(e, "backlog_frac", c.backlog_frac);
    get(e, "defer_frac", c.defer_frac);
    auto& r = c.engine.repair;
    if (e.contains("policy")) r.policy = parse_policy(e["policy"].get<std::string>());
    if (e.contains("locate"))
      r.locate = e["locate"].get<std::string>() == "exact" ? LocateMode::Exact : LocateMode::Local;
    get(e, "L_d", r.L_d);
    get(e, "T", r.salc.T);
    get(e, "delta_in", r.wolverine.delta_in);
    r.wolverine.C_s = 2 * r.wolverine.delta_in;  // Wolverine §5.1: C_s = 2·delta_in
    get(e, "C_s", r.wolverine.C_s);
    get(e, "tau_risk", r.tau_risk);
  }
  if (j.contains("load")) {
    const auto& l = j["load"];
    get(l, "search_threads", c.search_threads);
    if (l.contains("mode")) c.fixed_rate = l["mode"].get<std::string>() == "fixed";
    get(l, "search_qps_per_thread", c.search_qps_per_thread);
    get(l, "k", c.k);
    get(l, "L_search", c.L_search);
    get(l, "update_ops_per_sec", c.update_ops_per_sec);
    get(l, "settle_seconds", c.settle_seconds);
    get(l, "allow_oversubscribe", c.allow_oversubscribe);
  }
  return c;
}

nlohmann::json to_json(const RunConfig& c) {
  const auto& r = c.engine.repair;
  return {
      {"name", c.name},
      {"seed", c.seed},
      {"dataset",
       {{"base", c.base}, {"queries", c.queries}, {"max_base", c.max_base}, {"recall_queries", c.recall_queries}}},
      {"workload",
       {{"kind", to_string(c.trace.workload)},
        {"rounds", c.trace.rounds},
        {"init_frac", c.trace.init_frac},
        {"update_frac", c.trace.update_frac},
        {"rho", c.trace.rho},
        {"variant_file", c.trace.variant_file},
        {"variant_map", c.trace.variant_map},
        {"clusters", c.trace.clusters},
        {"window_frac", c.trace.window_frac},
        {"seed", c.trace.seed}}},
      {"index",
       {{"R", c.index.R},
        {"R_relaxed", c.index.R_relaxed},
        {"L_build", c.index.L_build},
        {"alpha", c.index.alpha},
        {"build_passes", c.index.build_passes},
        {"build_threads", c.build_threads}}},
      {"engine",
       {{"version", to_string(c.engine.version)},
        {"trigger", to_string(c.engine.trigger)},
        {"tau_trig", c.engine.tau_trig},
        {"defer_limit", c.engine.defer_limit},
        {"backlog_limit", c.engine.backlog_limit},
        {"workers", c.engine.workers},
        {"rebuild_every", c.rebuild_every},
        {"backlog_frac", c.backlog_frac},
        {"defer_frac", c.defer_frac},
        {"policy", to_string(r.policy)},
        {"locate", r.locate == LocateMode::Exact ? "exact" : "local"},
        {"L_d", r.L_d},
        {"T", r.salc.T},
        {"delta_in", r.wolverine.delta_in},
        {"C_s", r.wolverine.C_s},
        {"tau_risk", r.tau_risk}}},
      {"load",
       {{"search_threads", c.search_threads},
        {"mode", c.fixed_rate ? "fixed" : "max"},
        {"search_qps_per_thread", c.search_qps_per_thread},
        {"k", c.k},
        {"L_search", c.L_search},
        {"update_ops_per_sec", c.update_ops_per_sec},
        {"settle_seconds", c.settle_seconds},
        {"allow_oversubscribe", c.allow_oversubscribe}}},
  };
}

}  // namespace bgr
