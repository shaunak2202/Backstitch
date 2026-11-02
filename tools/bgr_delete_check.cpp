// Phase 2 check: delete a fraction of an index and repair it under each
// router policy, then compare 10-recall@10 with lazy-only and a full rebuild.
// Also reports how many true in-neighbors CONDA's local locate misses
// (exact full scan on a sample of deletes; the scan is O(|V|) per delete).
//
//   bgr_delete_check --base data/sift1m/base.fvecs --max-base 100000
//     --queries data/sift1m/query.fvecs [--frac 0.1] [--R 64 --L-build 100
//     --alpha 1.2] [--Ls 20,40,64,100] [--miss-sample 500] [--name delete10_sift100k]
//     [--exact-all]    also run every policy with exact locate
//     [--locate-only]  only measure the locate miss rate (for L_d sweeps)
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>

#include "args.h"
#include "bgr/dataset_io.h"
#include "bgr/groundtruth.h"
#include "bgr/meta.h"
#include "bgr/pipeline/engine.h"

using namespace bgr;

int main(int argc, char** argv) {
  Args a(argc, argv);
  const uint32_t threads = a.u32("threads", machine_info().physical_cores);
  const uint64_t seed = a.u64("seed", 42);
  const auto base = read_vectors(a.req("base"), a.u32("max-base", 0));
  const auto queries = read_vectors(a.req("queries"), a.u32("max-queries", 0));
  const double frac = std::stod(a.str("frac", "0.1"));
  const auto Ls = a.u32_list("Ls", {20, 40, 64, 100});
  IndexParams p;
  p.dim = base.dim;
  p.capacity = base.n + 1;
  p.R = a.u32("R", 64);
  p.R_relaxed = p.R + 1;
  p.L_build = a.u32("L-build", 100);
  p.alpha = a.f32("alpha", 1.2f);
  RepairConfig rc;
  rc.L_d = a.u32("L-d", 128);
  rc.salc.T = a.u32("T", 2);
  rc.wolverine.delta_in = a.u32("delta-in", 32);
  rc.wolverine.C_s = 2 * rc.wolverine.delta_in;

  // Deleted rows: a seeded random fraction.
  std::vector<uint32_t> perm(base.n);
  for (uint32_t i = 0; i < base.n; ++i) perm[i] = i;
  Rng rng(seed);
  for (uint32_t i = base.n - 1; i > 0; --i) std::swap(perm[i], perm[rng.below(i + 1)]);
  const uint32_t ndel = static_cast<uint32_t>(frac * base.n);
  std::vector<uint32_t> dels(perm.begin(), perm.begin() + ndel);
  std::vector<uint8_t> is_del(base.n, 0);
  for (uint32_t d : dels) is_del[d] = 1;
  std::vector<uint32_t> live;
  for (uint32_t i = 0; i < base.n; ++i)
    if (!is_del[i]) live.push_back(i);
  const auto gt = brute_force_knn(base, &live, queries, 10, threads);

  // One built index, reused through save/load so every policy starts identical.
  const std::string dir = make_run_dir(a.str("results", source_dir() + "/results"), a.str("name", "delete_check"));
  const std::string cache = dir + "/raw/index.bin";
  {
    Index idx(p);
    std::vector<uint32_t> labels(base.n);
    for (uint32_t i = 0; i < base.n; ++i) labels[i] = i;
    const uint64_t t0 = now_ns();
    idx.build(base.data.data(), labels.data(), base.n, threads, seed);
    std::printf("built %u points in %.1f s\n", base.n, static_cast<double>(now_ns() - t0) / 1e9);
    idx.save(cache);
  }
  nlohmann::json cfg;
  for (auto& [k, v] : a.all()) cfg["args"][k] = v;
  cfg["index"] = {{"R", p.R}, {"R_relaxed", p.R_relaxed}, {"L_build", p.L_build}, {"alpha", p.alpha}, {"n", base.n}};
  cfg["repair"] = {{"L_d", rc.L_d}, {"T", rc.salc.T}, {"delta_in", rc.wolverine.delta_in}, {"C_s", rc.wolverine.C_s}};
  cfg["deleted"] = ndel;
  write_json(dir + "/config.json", cfg);
  write_json(dir + "/meta.json", run_meta(seed));

  auto recall_at = [&](const Index& idx, uint32_t L) {
    SearchScratch s(idx.capacity());
    std::vector<uint32_t> res;
    double sum = 0;
    for (uint32_t q = 0; q < queries.n; ++q) {
      idx.search(queries.row(q), 10, L, s, res);
      sum += recall_at_k(res, gt.row(q), 10);
    }
    return sum / queries.n;
  };

  std::ofstream csv(dir + "/policies.csv");
  csv << "variant,repair_seconds,cheap,careful,salc_light,salc_heavy,edges_added,unreachable_live,deleted_left,"
         "repaired_left,mean_out_degree";
  for (uint32_t L : Ls) csv << ",recall_L" << L;
  csv << "\n";
  auto report = [&](const std::string& name, Index& idx, double secs, const RepairOutcome& tot, uint64_t cheap,
                    uint64_t careful) {
    uint64_t edges = 0;
    for (NodeId u = 0; u < idx.size(); ++u)
      if (idx.state(u) == NodeState::Live) edges += idx.degree_unlocked(u);
    const auto inv = idx.check_invariants(true);
    csv << name << "," << secs << "," << cheap << "," << careful << "," << tot.salc_light << "," << tot.salc_heavy
        << "," << tot.edges_added << "," << idx.count_unreachable_live() << "," << idx.count_state(NodeState::Deleted)
        << "," << idx.count_state(NodeState::Repaired) << ","
        << static_cast<double>(edges) / static_cast<double>(idx.live_nodes().size() + 1);
    std::printf("%-22s %7.2fs inv=%s", name.c_str(), secs, inv.ok ? "ok" : inv.first_error.c_str());
    for (uint32_t L : Ls) {
      const double r = recall_at(idx, L);
      csv << "," << r;
      std::printf("  L%u=%.4f", L, r);
    }
    csv << "\n";
    std::printf("\n");
    csv.flush();
  };

  const bool locate_only = a.has("locate-only");
  // Lazy only: tombstones, no repair.
  if (!locate_only) {
    auto idx = Index::load(cache);
    for (uint32_t d : dels) idx->mark_deleted(idx->slot_of_label(d));
    report("lazy_only", *idx, 0, RepairOutcome{}, 0, 0);
  }
  // Each policy, repairing right after each delete (single thread, deterministic).
  for (auto pol : {RouterPolicy::CheapOnly, RouterPolicy::CarefulOnly, RouterPolicy::Routed}) {
    if (locate_only) break;
    for (auto mode : {LocateMode::Local, LocateMode::Exact}) {
      if (mode == LocateMode::Exact && !a.has("exact-all")) continue;
      auto idx = Index::load(cache);
      RepairConfig c = rc;
      c.policy = pol;
      c.locate = mode;
      Repairer rep(*idx, c);
      RepairOutcome tot;
      uint64_t cheap = 0, careful = 0;
      const uint64_t t0 = now_ns();
      for (uint32_t d : dels) {
        const NodeId slot = idx->slot_of_label(d);
        idx->mark_deleted(slot);
        const auto o = rep.repair({slot, 0, 0, Lane::Urgent});
        cheap += o.fix == Fix::Cheap;
        careful += o.fix == Fix::Careful;
        tot.salc_light += o.salc_light;
        tot.salc_heavy += o.salc_heavy;
        tot.edges_added += o.edges_added;
      }
      report(to_string(pol) + (mode == LocateMode::Exact ? "+exact" : ""), *idx,
             static_cast<double>(now_ns() - t0) / 1e9, tot, cheap, careful);
    }
  }
  // Full rebuild over the live set (recall upper bound).
  if (!locate_only) {
    auto idx = Index::load(cache);
    for (uint32_t d : dels) idx->mark_deleted(idx->slot_of_label(d));
    const uint64_t t0 = now_ns();
    auto fresh = rebuild_from_live(*idx, threads, seed + 1);
    report("rebuild", *fresh, static_cast<double>(now_ns() - t0) / 1e9, RepairOutcome{}, 0, 0);
  }
  // Locate miss rate: local vs exact in-neighbors at delete time, on a sample,
  // with the cheap fix applied in between so the graph evolves as in a run.
  {
    auto idx = Index::load(cache);
    RepairConfig c = rc;
    c.policy = RouterPolicy::CheapOnly;
    Repairer rep(*idx, c);
    SearchScratch s(idx->capacity());
    std::vector<NodeId> local, exact;
    const uint32_t sample = a.u32("miss-sample", 500), every = std::max<uint32_t>(1, ndel / sample);
    uint64_t found = 0, total = 0, sampled = 0, zero_found = 0;
    for (uint32_t i = 0; i < ndel; ++i) {
      const NodeId slot = idx->slot_of_label(dels[i]);
      idx->mark_deleted(slot);
      if (i % every == 0) {
        locate_in_neighbors(*idx, slot, LocateMode::Local, rc.L_d, s, local);
        locate_in_neighbors(*idx, slot, LocateMode::Exact, rc.L_d, s, exact);
        found += local.size();
        total += exact.size();
        zero_found += !exact.empty() && local.empty();
        ++sampled;
      }
      rep.repair({slot, 0, 0, Lane::Urgent});
    }
    const double miss = total ? 1.0 - static_cast<double>(found) / static_cast<double>(total) : 0.0;
    write_json(dir + "/locate.json", {{"sampled_deletes", sampled},
                                      {"in_neighbors_exact", total},
                                      {"in_neighbors_found_local", found},
                                      {"miss_rate", miss},
                                      {"deletes_with_none_found", zero_found},
                                      {"L_d", rc.L_d}});
    std::printf("locate: local search found %llu of %llu in-neighbors over %llu sampled deletes (miss rate %.4f)\n",
                static_cast<unsigned long long>(found), static_cast<unsigned long long>(total),
                static_cast<unsigned long long>(sampled), miss);
  }
  std::filesystem::remove(cache);
  std::printf("results in %s\n", dir.c_str());
  return 0;
}
