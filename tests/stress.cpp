// Concurrency stress test (Phase 3). Runs searches, inserts, deletes and
// background repair together, then checks the graph invariants.
//
//   bgr_stress [--seconds 10] [--n 5000] [--searchers 2] [--workers 2]
//              [--base data/sift1m/base.fvecs --max-base 100000]
//              [--policy routed] [--trigger every_delete] [--seed 1]
//
// Also checks rule 4 while running: a search must never return a label whose
// delete completed before that search started.
#include <atomic>
#include <cstdio>
#include <thread>

#include "../tools/args.h"
#include "bgr/dataset_io.h"
#include "bgr/pipeline/engine.h"
#include "test_util.h"

using namespace bgr;

int main(int argc, char** argv) {
  Args a(argc, argv);
  const uint32_t seconds = a.u32("seconds", 10);
  const uint32_t searchers = a.u32("searchers", 2), workers = a.u32("workers", 2);
  Matrix<float> data;
  if (a.has("base"))
    data = read_vectors(a.str("base"), a.u32("max-base", 100000));
  else
    data = tutil::make_data(a.u32("n", 5000), 32, a.u64("seed", 1));
  const uint32_t n = data.n, n0 = n / 2;  // half built, half inserted over time
  std::printf("stress: %u points (dim %u), %u s, %u searchers, %u workers\n", n, data.dim, seconds, searchers, workers);

  // Every label can be inserted many times over (as fresh labels), so the
  // test can run for minutes: label = row + n * generation.
  // Capacity for ~25K inserts per second of runtime (no slot reuse in v1).
  const uint64_t cap64 = std::max<uint64_t>(4ULL * n, n0 + 25000ULL * seconds) + 1;
  const uint32_t max_generations = static_cast<uint32_t>(cap64 / n + 2);
  IndexParams p = tutil::small_params(data.dim, static_cast<uint32_t>(cap64));
  p.R = a.u32("R", 32);
  p.R_relaxed = p.R + 1;
  auto idx = std::make_unique<Index>(p);
  idx->reserve_labels(n * max_generations);
  {
    std::vector<uint32_t> labels(n0);
    for (uint32_t i = 0; i < n0; ++i) labels[i] = i;
    idx->build(data.data.data(), labels.data(), n0, 4, 7);
  }
  EngineConfig ec;
  ec.version = Version::Background;
  ec.trigger = parse_trigger(a.str("trigger", "every_delete"));
  ec.backlog_limit = 64;
  ec.defer_limit = 64;
  ec.workers = workers;
  ec.repair.policy = parse_policy(a.str("policy", "routed"));
  ec.repair.wolverine = {16, 32};
  Engine engine(*idx, ec);

  const uint32_t label_cap = n * max_generations;
  std::unique_ptr<std::atomic<uint64_t>[]> deleted_at(new std::atomic<uint64_t>[label_cap]);
  for (uint32_t i = 0; i < label_cap; ++i) deleted_at[i].store(0);
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> violations{0}, searches{0}, inserts{0}, deletes{0};

  std::vector<std::thread> th;
  for (uint32_t t = 0; t < searchers; ++t)
    th.emplace_back([&, t] {
      SearchScratch s(idx->capacity());
      std::vector<uint32_t> res;
      Rng rng(100 + t);
      while (!stop.load(std::memory_order_relaxed)) {
        const uint64_t t0 = now_ns();
        idx->search(data.row(static_cast<uint32_t>(rng.below(n))), 10, 48, s, res);
        for (uint32_t lab : res) {
          const uint64_t del = deleted_at[lab].load(std::memory_order_acquire);
          if (del != 0 && del < t0) violations.fetch_add(1);
        }
        searches.fetch_add(1, std::memory_order_relaxed);
      }
    });
  // One update thread: alternate a delete of a random live label and an
  // insert of the next row (as a new label), keeping the live set near n0.
  th.emplace_back([&] {
    SearchScratch s(idx->capacity());
    PruneScratch ps;
    Rng rng(7);
    std::vector<uint32_t> live(n0);
    for (uint32_t i = 0; i < n0; ++i) live[i] = i;
    uint64_t next_row = n0;
    const uint64_t deadline = now_ns() + static_cast<uint64_t>(seconds) * 1000000000ULL;
    while (now_ns() < deadline && idx->size() + 2 < idx->capacity()) {
      const size_t k = static_cast<size_t>(rng.below(live.size()));
      const uint32_t lab = live[k];
      live[k] = live.back();
      live.pop_back();
      if (engine.remove(lab, 0)) {
        deleted_at[lab].store(now_ns(), std::memory_order_release);
        deletes.fetch_add(1);
      }
      const uint32_t new_label = static_cast<uint32_t>(next_row % n + n * (next_row / n));
      if (new_label >= label_cap) break;
      engine.insert(new_label, data.row(static_cast<uint32_t>(next_row % n)), s, ps);
      live.push_back(new_label);
      ++next_row;
      inserts.fetch_add(1);
    }
    stop = true;
  });
  // A reachability probe running concurrently (read-only).
  th.emplace_back([&] {
    while (!stop.load()) {
      (void)idx->count_unreachable_live();
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
  });
  for (auto& t : th) t.join();
  engine.flush_parked(0);
  engine.wait_idle();
  engine.stop(true);

  const auto inv = idx->check_invariants(true);
  const uint64_t unreachable = idx->count_unreachable_live();
  const auto recs = engine.take_records();
  uint64_t careful = 0;
  for (const auto& r : recs) careful += r.out.fix == Fix::Careful;
  std::printf("searches %llu, inserts %llu, deletes %llu, repairs %zu (careful %llu), backlog %llu\n",
              static_cast<unsigned long long>(searches.load()), static_cast<unsigned long long>(inserts.load()),
              static_cast<unsigned long long>(deletes.load()), recs.size(), static_cast<unsigned long long>(careful),
              static_cast<unsigned long long>(engine.backlog()));
  std::printf("invariants: %s%s; unreachable live: %llu; rule-4 violations: %llu\n",
              inv.ok ? "ok" : "FAILED: ", inv.ok ? "" : inv.first_error.c_str(),
              static_cast<unsigned long long>(unreachable), static_cast<unsigned long long>(violations.load()));
  const bool pass = inv.ok && violations.load() == 0 && engine.backlog() == 0 && recs.size() == deletes.load();
  std::printf("%s\n", pass ? "PASS" : "FAIL");
  return pass ? 0 : 1;
}
