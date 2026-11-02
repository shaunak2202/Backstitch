// Static index check (Phase 1): build or load a Vamana index, then sweep the
// search list size L_s and record 10-recall@10 and QPS.
//
//   bgr_static --base data/sift1m/base.fvecs --queries data/sift1m/query.fvecs
//     [--max-base N] [--gt gt.ivecs] [--R 64 --L-build 100 --alpha 1.2]
//     [--threads T] [--index-cache path] [--Ls 10,20,...] [--name static_sift1m]
//
// Writes results/<name>/<timestamp>/{config.json, meta.json, sweep.csv,
// build.json, raw/latency_L<L>.u64}. Ground truth is computed by brute force
// over the indexed rows unless --gt is given.
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>

#include "args.h"
#include "bgr/dataset_io.h"
#include "bgr/groundtruth.h"
#include "bgr/index.h"
#include "bgr/meta.h"

using namespace bgr;

namespace {

double pct(std::vector<uint64_t> v, double p) {
  if (v.empty()) return 0;
  std::sort(v.begin(), v.end());
  const size_t i = std::min(v.size() - 1, static_cast<size_t>(p / 100.0 * static_cast<double>(v.size())));
  return static_cast<double>(v[i]) / 1e3;  // microseconds
}

}  // namespace

int main(int argc, char** argv) {
  Args a(argc, argv);
  const MachineInfo mi = machine_info();
  const uint32_t threads = a.u32("threads", mi.physical_cores);
  const uint64_t seed = a.u64("seed", 42);
  const std::string name = a.str("name", "static");
  const auto base = read_vectors(a.req("base"), a.u32("max-base", 0));
  const auto queries = read_vectors(a.req("queries"), a.u32("max-queries", 0));
  std::printf("base %u x %u, queries %u\n", base.n, base.dim, queries.n);

  IndexParams p;
  p.dim = base.dim;
  p.capacity = base.n + 1;
  p.R = a.u32("R", 64);
  p.R_relaxed = a.u32("R-relaxed", p.R + 1);
  p.L_build = a.u32("L-build", 100);
  p.alpha = a.f32("alpha", 1.2f);
  p.build_passes = a.u32("passes", 2);

  std::unique_ptr<Index> idx;
  double build_s = 0;
  const std::string cache = a.str("index-cache");
  bool loaded = false;
  if (!cache.empty() && std::filesystem::exists(cache)) {
    idx = Index::load(cache);
    loaded = true;
    std::printf("loaded index from %s\n", cache.c_str());
  } else {
    idx = std::make_unique<Index>(p);
    std::vector<uint32_t> labels(base.n);
    for (uint32_t i = 0; i < base.n; ++i) labels[i] = i;
    const uint64_t t0 = now_ns();
    idx->build(base.data.data(), labels.data(), base.n, threads, seed);
    build_s = static_cast<double>(now_ns() - t0) / 1e9;
    std::printf("built in %.1f s with %u threads\n", build_s, threads);
    if (!cache.empty()) idx->save(cache);
  }
  const IndexParams& ip = idx->params();
  const auto inv = idx->check_invariants(true);
  if (!inv.ok) {
    std::fprintf(stderr, "invariant violated: %s\n", inv.first_error.c_str());
    return 1;
  }
  const uint64_t unreachable = idx->count_unreachable_live();

  Matrix<int32_t> gt;
  if (a.has("gt")) {
    gt = read_int_vectors(a.str("gt"));
  } else {
    const uint64_t t0 = now_ns();
    gt = brute_force_knn(base, nullptr, queries, 10, threads);
    std::printf("brute-force ground truth in %.1f s\n", static_cast<double>(now_ns() - t0) / 1e9);
  }

  const std::string dir = make_run_dir(a.str("results", source_dir() + "/results"), name);
  nlohmann::json cfg;
  for (auto& [k, v] : a.all()) cfg["args"][k] = v;
  cfg["index"] = {{"R", ip.R},         {"R_relaxed", ip.R_relaxed},       {"L_build", ip.L_build},
                  {"alpha", ip.alpha}, {"build_passes", ip.build_passes}, {"n", base.n},
                  {"dim", base.dim}};
  cfg["threads"] = threads;
  write_json(dir + "/config.json", cfg);
  write_json(dir + "/meta.json", run_meta(seed));
  uint64_t edges = 0;
  for (NodeId u = 0; u < idx->size(); ++u) edges += idx->degree_unlocked(u);
  write_json(dir + "/build.json", {{"build_seconds", build_s},
                                   {"loaded_from_cache", loaded},
                                   {"build_threads", threads},
                                   {"mean_out_degree", static_cast<double>(edges) / idx->size()},
                                   {"unreachable_live", unreachable}});

  std::ofstream csv(dir + "/sweep.csv");
  csv << "L_s,recall_at_10,qps_1thread,qps_" << threads << "threads,p50_us,p99_us,p999_us,mean_hops,mean_dist_cmps\n";
  std::printf("%6s %8s %10s %10s %8s %8s %8s\n", "L_s", "recall", "QPS(1t)", "QPS(mt)", "p50us", "p99us", "hops");
  for (uint32_t L : a.u32_list("Ls", {10, 15, 20, 30, 40, 50, 75, 100, 150, 200})) {
    // Single-thread pass: per-query latency and recall.
    SearchScratch s(idx->capacity());
    std::vector<uint32_t> res;
    std::vector<uint64_t> lat(queries.n);
    double rsum = 0, hops = 0, cmps = 0;
    const uint64_t t0 = now_ns();
    for (uint32_t q = 0; q < queries.n; ++q) {
      SearchStats st;
      const uint64_t a0 = now_ns();
      idx->search(queries.row(q), 10, L, s, res, &st);
      lat[q] = now_ns() - a0;
      rsum += recall_at_k(res, gt.row(q), 10);
      hops += st.hops;
      cmps += st.dist_cmps;
    }
    const double qps1 = queries.n / (static_cast<double>(now_ns() - t0) / 1e9);
    // Multi-thread pass: throughput only.
    std::atomic<uint32_t> next{0};
    std::vector<std::thread> pool;
    const uint64_t t1 = now_ns();
    for (uint32_t t = 0; t < threads; ++t)
      pool.emplace_back([&] {
        SearchScratch ss(idx->capacity());
        std::vector<uint32_t> r;
        for (uint32_t q; (q = next.fetch_add(1)) < queries.n;) idx->search(queries.row(q), 10, L, ss, r);
      });
    for (auto& th : pool) th.join();
    const double qpsm = queries.n / (static_cast<double>(now_ns() - t1) / 1e9);
    const double recall = rsum / queries.n;
    csv << L << "," << recall << "," << qps1 << "," << qpsm << "," << pct(lat, 50) << "," << pct(lat, 99) << ","
        << pct(lat, 99.9) << "," << hops / queries.n << "," << cmps / queries.n << "\n";
    std::printf("%6u %8.4f %10.0f %10.0f %8.1f %8.1f %8.1f\n", L, recall, qps1, qpsm, pct(lat, 50), pct(lat, 99),
                hops / queries.n);
    std::ofstream raw(dir + "/raw/latency_L" + std::to_string(L) + ".u64", std::ios::binary);
    raw.write(reinterpret_cast<const char*>(lat.data()), static_cast<std::streamsize>(lat.size() * sizeof(uint64_t)));
  }
  std::printf("results in %s\n", dir.c_str());
  return 0;
}
