// Prepares the untimed inputs of a run config ahead of time: the trace, the
// per-round ground truth and the initial index (all cached under data/).
// bgr_run does the same lazily; this lets scripts/run_all.sh prepare
// everything before the timed runs start.
//
//   bgr_trace --config configs/rq1_background.json [--override '{...}'] [--info]
#include <cstdio>
#include <filesystem>
#include <fstream>

#include "args.h"
#include "bgr/bench/runner.h"
#include "bgr/meta.h"

using namespace bgr;

int main(int argc, char** argv) {
  Args a(argc, argv);
  std::ifstream f(a.req("config"));
  nlohmann::json j = nlohmann::json::parse(f, nullptr, true, true);
  if (a.has("override")) j.merge_patch(nlohmann::json::parse(a.str("override")));
  RunConfig c = parse_run_config(j);
  const uint32_t threads = machine_info().physical_cores;
  const auto base = read_vectors(c.base, c.max_base);
  Trace t;
  if (std::filesystem::exists(trace_cache_path(c))) {
    t = Trace::load(trace_cache_path(c));
  } else {
    std::filesystem::create_directories(std::filesystem::path(trace_cache_path(c)).parent_path());
    t = generate_trace(base, c.trace);
    t.save(trace_cache_path(c));
  }
  std::printf("trace %s: %s, %zu initial, %zu rounds, %llu inserts, %u extra vectors\n", trace_cache_path(c).c_str(),
              to_string(t.workload).c_str(), t.initial.size(), t.rounds.size(),
              static_cast<unsigned long long>(t.total_inserts()), t.extra.n);
  if (a.has("info")) return 0;
  if (!std::filesystem::exists(gt_cache_path(c))) {
    auto q = read_vectors(c.queries, c.recall_queries);
    const uint64_t t0 = now_ns();
    write_ibin(gt_cache_path(c), trace_ground_truth(base, t, q, c.k, threads));
    std::printf("ground truth %s in %.1f s\n", gt_cache_path(c).c_str(), static_cast<double>(now_ns() - t0) / 1e9);
  }
  if (!std::filesystem::exists(index_cache_path(c))) {
    IndexParams ip = c.index;
    ip.dim = base.dim;
    ip.capacity = static_cast<uint32_t>(t.initial.size() + 1);
    Index idx(ip);
    idx.reserve_labels(t.num_labels());
    std::vector<float> data(t.initial.size() * base.dim);
    for (size_t i = 0; i < t.initial.size(); ++i)
      std::copy(t.vector_of(base, t.initial[i]), t.vector_of(base, t.initial[i]) + base.dim,
                data.begin() + static_cast<std::ptrdiff_t>(i * base.dim));
    const uint64_t t0 = now_ns();
    idx.build(data.data(), t.initial.data(), static_cast<uint32_t>(t.initial.size()), threads, c.seed);
    idx.save(index_cache_path(c));
    std::printf("index %s built in %.1f s\n", index_cache_path(c).c_str(), static_cast<double>(now_ns() - t0) / 1e9);
  }
  return 0;
}
