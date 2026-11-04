#include <gtest/gtest.h>

#include <filesystem>
#include <set>

#include "bgr/bench/trace.h"
#include "bgr/groundtruth.h"
#include "test_util.h"

using namespace bgr;

namespace {

void check_consistent(const Trace& t) {
  std::vector<uint8_t> live(t.num_labels(), 0), ever(t.num_labels(), 0);
  for (uint32_t l : t.initial) live[l] = ever[l] = 1;
  for (const auto& r : t.rounds)
    for (const auto& op : r) {
      ASSERT_LT(op.label, t.num_labels());
      if (op.type == OpType::Delete) {
        ASSERT_TRUE(live[op.label]) << "delete of a label that is not live";
        live[op.label] = 0;
      } else {
        ASSERT_FALSE(ever[op.label]) << "labels must be fresh";
        live[op.label] = ever[op.label] = 1;
      }
    }
  // A base row is never live under two labels at once.
  std::set<uint32_t> rows;
  for (uint32_t l = 0; l < live.size(); ++l) {
    if (live[l]) {
      ASSERT_TRUE(rows.insert(t.label_src[l]).second);
    }
  }
}

}  // namespace

TEST(Trace, RandomChurnIsDeterministicAndOnePercent) {
  auto base = tutil::make_data(2000, 8, 41);
  TraceParams p;
  p.rounds = 30;
  auto a = generate_trace(base, p), b = generate_trace(base, p);
  ASSERT_EQ(a.rounds.size(), 30u);
  for (size_t r = 0; r < a.rounds.size(); ++r) {
    ASSERT_EQ(a.rounds[r].size(), b.rounds[r].size());
    for (size_t i = 0; i < a.rounds[r].size(); ++i) {
      EXPECT_EQ(a.rounds[r][i].label, b.rounds[r][i].label);
      EXPECT_EQ(a.rounds[r][i].type, b.rounds[r][i].type);
    }
  }
  EXPECT_EQ(a.initial.size(), 1800u);
  size_t dels = 0;
  for (const auto& op : a.rounds[0]) dels += op.type == OpType::Delete;
  EXPECT_EQ(dels, 18u);
  EXPECT_EQ(a.rounds[0].size(), 36u);
  check_consistent(a);
  p.seed = 43;
  auto c = generate_trace(base, p);
  EXPECT_NE(c.rounds[0][0].label * 1000 + c.rounds[0][1].label, a.rounds[0][0].label * 1000 + a.rounds[0][1].label);
}

TEST(Trace, ReplacementInsertsCloseVariants) {
  auto base = tutil::make_data(1000, 16, 42);
  TraceParams p;
  p.workload = Workload::Replacement;
  p.rounds = 10;
  auto t = generate_trace(base, p);
  check_consistent(t);
  EXPECT_EQ(t.extra.n, 10u * 9u);
  for (const auto& r : t.rounds)
    for (size_t i = 0; i + 1 < r.size(); i += 2) {
      ASSERT_EQ(r[i].type, OpType::Delete);
      ASSERT_EQ(r[i + 1].type, OpType::Insert);
      const float d = l2sq(t.vector_of(base, r[i].label), t.vector_of(base, r[i + 1].label), 16);
      EXPECT_GT(d, 0.0f);
    }
}

TEST(Trace, DriftingDeletesOldestFirst) {
  auto base = tutil::make_data(2000, 8, 43);
  TraceParams p;
  p.workload = Workload::Drifting;
  p.rounds = 20;
  p.clusters = 8;
  auto t = generate_trace(base, p);
  check_consistent(t);
  uint32_t expect_oldest = 0, expect_next = 1000;
  for (const auto& r : t.rounds)
    for (const auto& op : r) {
      if (op.type == OpType::Delete)
        EXPECT_EQ(op.label, expect_oldest++);
      else
        EXPECT_EQ(op.label, expect_next++);
    }
}

TEST(Trace, SaveLoadRoundTrip) {
  auto base = tutil::make_data(500, 8, 44);
  TraceParams p;
  p.workload = Workload::Replacement;
  p.rounds = 5;
  auto t = generate_trace(base, p);
  const auto path = (std::filesystem::temp_directory_path() / "bgr_trace.bin").string();
  t.save(path);
  auto u = Trace::load(path);
  EXPECT_EQ(u.initial, t.initial);
  EXPECT_EQ(u.label_src, t.label_src);
  EXPECT_EQ(u.extra.data, t.extra.data);
  EXPECT_EQ(u.rounds.size(), t.rounds.size());
  EXPECT_EQ(u.workload, Workload::Replacement);
  std::filesystem::remove(path);
}

TEST(Trace, IncrementalGroundTruthEqualsBruteForceEveryRound) {
  auto base = tutil::make_data(1500, 12, 45);
  auto queries = tutil::make_data(40, 12, 46);
  for (auto w : {Workload::RandomChurn, Workload::Replacement, Workload::Drifting}) {
    TraceParams p;
    p.workload = w;
    p.rounds = 25;
    p.update_frac = 0.05;
    p.clusters = 6;
    auto t = generate_trace(base, p);
    auto gt = trace_ground_truth(base, t, queries, 10, 3, 20);  // small M to force recomputes
    auto all = combined_vectors(base, t);
    auto lives = t.live_sets();
    for (size_t r = 0; r < lives.size(); ++r) {
      std::vector<uint32_t> rows;
      std::vector<uint32_t> row_to_label(all.n, kNoLabel);
      for (uint32_t l : lives[r]) {
        rows.push_back(t.label_src[l]);
        row_to_label[t.label_src[l]] = l;
      }
      auto bf = brute_force_knn(all, &rows, queries, 10, 3);
      for (uint32_t q = 0; q < queries.n; ++q)
        for (uint32_t j = 0; j < 10; ++j)
          ASSERT_EQ(gt.row(static_cast<uint32_t>(r) * queries.n + q)[j],
                    static_cast<int32_t>(row_to_label[bf.row(q)[j]]))
              << to_string(w) << " round " << r << " query " << q;
    }
  }
}
