#include <gtest/gtest.h>

#include <algorithm>
#include <set>

#include "bgr/groundtruth.h"
#include "bgr/repair/repairer.h"
#include "test_util.h"

using namespace bgr;

namespace {

// Builds an index over 2-D points and then overwrites the adjacency lists
// with exactly `lists` (slot -> out-neighbors). Slot = label + 1.
std::unique_ptr<Index> hand_graph(const std::vector<std::pair<float, float>>& pts, uint32_t R,
                                  const std::vector<std::vector<NodeId>>& lists) {
  IndexParams p;
  p.dim = 2;
  p.capacity = static_cast<uint32_t>(pts.size()) + 1;
  p.R = R;
  p.R_relaxed = R + 1;
  p.L_build = 8;
  auto idx = std::make_unique<Index>(p);
  std::vector<float> data;
  for (auto& [x, y] : pts) {
    data.push_back(x);
    data.push_back(y);
  }
  std::vector<uint32_t> labels(pts.size());
  for (uint32_t i = 0; i < labels.size(); ++i) labels[i] = i;
  idx->build(data.data(), labels.data(), static_cast<uint32_t>(pts.size()), 1, 1);
  std::vector<NodeId> tmp;
  for (NodeId u = 0; u < lists.size(); ++u)
    idx->update_list(u, tmp, [&](NodeState, std::vector<NodeId>& l) {
      l = lists[u];
      return true;
    });
  return idx;
}

std::set<NodeId> nbr_set(const Index& idx, NodeId u) {
  std::vector<NodeId> v;
  idx.copy_neighbors(u, v);
  return {v.begin(), v.end()};
}

double mean_recall(const Index& idx, const Matrix<float>& queries, const Matrix<int32_t>& gt, uint32_t L) {
  SearchScratch s(idx.capacity());
  std::vector<uint32_t> res;
  double sum = 0;
  for (uint32_t q = 0; q < queries.n; ++q) {
    idx.search(queries.row(q), 10, L, s, res);
    sum += recall_at_k(res, gt.row(q), 10);
  }
  return sum / queries.n;
}

}  // namespace

// Greator Figure 7 / Examples 1-2 (§5.1), R = 3. Labels: v0..v6; slots +1.
// v1 is deleted; N_out(v0) = {v1, v2, v3}, N_out(v1) = {v4, v5, v6}, v5 is the
// survivor closest to v1.
class GreatorFigure7 : public ::testing::Test {
 protected:
  void SetUp() override {
    //            v0       v1      v2      v3       v4          v5      v6
    pts_ = {{0, 0}, {2, 0}, {0, 2}, {0, -2}, {3.5f, 1.5f}, {3, 0}, {3.5f, -1.5f}};
    const NodeId v0 = 1, v1 = 2, v2 = 3, v3 = 4, v4 = 5, v5 = 6, v6 = 7;
    lists_ = {{v0}, {v1, v2, v3}, {v4, v5, v6}, {v0}, {v0}, {v5}, {v1}, {v5}};
    (void)v6;
  }
  std::vector<std::pair<float, float>> pts_;
  std::vector<std::vector<NodeId>> lists_;
};

TEST_F(GreatorFigure7, SalcLightRepairAddsClosestSurvivorWithoutPruning) {
  auto idx = hand_graph(pts_, 3, lists_);
  ASSERT_TRUE(idx->mark_deleted(2));
  RepairOutcome out;
  PruneScratch ps;
  salc_repair_node(*idx, 1, SalcParams{2}, out, ps);
  EXPECT_EQ(nbr_set(*idx, 1), (std::set<NodeId>{3, 4, 6}));  // {v2, v3, v5}
  EXPECT_EQ(out.salc_light, 1u);
  EXPECT_EQ(out.salc_heavy, 0u);
  EXPECT_EQ(out.prunes, 0u);  // Example 2: "avoids triggering costly neighbor pruning"
  EXPECT_TRUE(idx->check_invariants(true).ok);
}

TEST_F(GreatorFigure7, NaiveRepairPrunesToTheSameSet) {
  // T = 1 forces the heavy path = FreshDiskANN Alg. 4 / Greator Alg. 1:
  // 5 candidates > R, RobustPrune keeps {v2, v3, v5} (Example 1).
  auto idx = hand_graph(pts_, 3, lists_);
  ASSERT_TRUE(idx->mark_deleted(2));
  RepairOutcome out;
  PruneScratch ps;
  salc_repair_node(*idx, 1, SalcParams{1}, out, ps);
  EXPECT_EQ(nbr_set(*idx, 1), (std::set<NodeId>{3, 4, 6}));
  EXPECT_EQ(out.salc_heavy, 1u);
  EXPECT_EQ(out.prunes, 1u);
}

TEST_F(GreatorFigure7, KSlotFormula) {
  // R = 3, |C| = 2, |N_out| = 3: slot = 1, k_slot = max(floor(1/3), 1) = 1.
  // With R = 9 and the same lists, slot = 7, k_slot = floor(7/3) = 2: v5 and v4/v6.
  auto idx = hand_graph(pts_, 9, lists_);
  ASSERT_TRUE(idx->mark_deleted(2));
  RepairOutcome out;
  PruneScratch ps;
  salc_repair_node(*idx, 1, SalcParams{2}, out, ps);
  auto s = nbr_set(*idx, 1);
  EXPECT_EQ(s.size(), 4u);
  EXPECT_TRUE(s.count(6));  // v5 first
}

TEST(Wolverine, CandidateRegion) {
  // p = (0,0), p_out = (2,0): d(p,p_out)^2 = 4.
  auto cr = [](float x, float y) {
    const float dxp = x * x + y * y, dxo = (x - 2) * (x - 2) + y * y;
    return in_candidate_region(dxp, dxo, 4.0f);
  };
  // CR is the part of the crescent beside p_out on p's side (Fig. 5b).
  EXPECT_TRUE(cr(1.5f, 1.9f));    // all three conditions hold
  EXPECT_TRUE(cr(1.9f, 1.95f));   // 3.81 + 4 > 7.41: still acute
  EXPECT_FALSE(cr(3.0f, 0.5f));   // beyond p_out: angle x-p_out-p is obtuse
  EXPECT_FALSE(cr(1.0f, 0.0f));   // too close to p (condition 1 fails)
  EXPECT_FALSE(cr(5.0f, 0.0f));   // too far from p_out (condition 2 fails)
}

TEST(Wolverine, AddsInEdgesToOutNeighborsAndRemovesInEdges) {
  auto data = tutil::make_data(3000, 16, 21);
  auto idx = tutil::build_index(data, data.n, data.n + 1);
  RepairConfig cfg;
  cfg.policy = RouterPolicy::CarefulOnly;
  cfg.wolverine = {8, 16};
  Repairer rep(*idx, cfg);
  uint32_t added = 0;
  for (uint32_t lab = 0; lab < 100; ++lab) {
    const NodeId d = idx->slot_of_label(lab);
    idx->mark_deleted(d);
    auto out = rep.repair({d, 0, 0, Lane::Urgent});
    EXPECT_EQ(out.fix, Fix::Careful);
    added += out.edges_added;
  }
  EXPECT_GT(added, 0u);
  auto r = idx->check_invariants(true);
  EXPECT_TRUE(r.ok) << r.first_error;
}

TEST(Locate, LocalIsSubsetOfExactAndReportsMisses) {
  auto data = tutil::make_data(4000, 24, 22);
  auto idx = tutil::build_index(data, data.n, data.n + 1);
  SearchScratch s(idx->capacity());
  std::vector<NodeId> local, exact;
  uint64_t found = 0, total = 0;
  for (uint32_t lab = 0; lab < 200; ++lab) {
    const NodeId d = idx->slot_of_label(lab);
    idx->mark_deleted(d);
    locate_in_neighbors(*idx, d, LocateMode::Local, 128, s, local);
    locate_in_neighbors(*idx, d, LocateMode::Exact, 128, s, exact);
    std::set<NodeId> ex(exact.begin(), exact.end());
    for (NodeId u : local) EXPECT_TRUE(ex.count(u)) << "local found a non-in-neighbor";
    found += local.size();
    total += exact.size();
  }
  const double miss = 1.0 - static_cast<double>(found) / static_cast<double>(total);
  std::printf("[locate] local search found %llu of %llu in-neighbors (miss rate %.4f)\n",
              static_cast<unsigned long long>(found), static_cast<unsigned long long>(total), miss);
  EXPECT_LT(miss, 0.5);
}

TEST(Router, PolicyAndThreshold) {
  auto data = tutil::make_data(500, 8, 23);
  auto idx = tutil::build_index(data, data.n, data.n + 1);
  RepairConfig cfg;
  Repairer routed(*idx, cfg);
  EXPECT_EQ(routed.tau_risk(), idx->params().R / 8);
  EXPECT_EQ(routed.route(0), Fix::Careful);
  EXPECT_EQ(routed.route(static_cast<int32_t>(routed.tau_risk())), Fix::Careful);
  EXPECT_EQ(routed.route(static_cast<int32_t>(routed.tau_risk()) + 1), Fix::Cheap);
  cfg.policy = RouterPolicy::CheapOnly;
  EXPECT_EQ(Repairer(*idx, cfg).route(0), Fix::Cheap);
  cfg.policy = RouterPolicy::CarefulOnly;
  EXPECT_EQ(Repairer(*idx, cfg).route(1000), Fix::Careful);
  EXPECT_EQ(parse_policy("routed"), RouterPolicy::Routed);
  EXPECT_THROW(parse_policy("bogus"), std::invalid_argument);
}

TEST(Repair, RepairIsIdempotentAndIgnoresLiveNodes) {
  auto data = tutil::make_data(800, 8, 24);
  auto idx = tutil::build_index(data, data.n, data.n + 1);
  Repairer rep(*idx, RepairConfig{});
  const NodeId d = idx->slot_of_label(7);
  EXPECT_EQ(rep.repair({d, 0, 0, Lane::Urgent}).fix, Fix::None);  // live: nothing to do
  idx->mark_deleted(d);
  EXPECT_NE(rep.repair({d, 0, 0, Lane::Urgent}).fix, Fix::None);
  EXPECT_EQ(rep.repair({d, 0, 0, Lane::Urgent}).fix, Fix::None);  // already repaired
  EXPECT_TRUE(is_tombstoned(idx->state(d)));
  EXPECT_NE(idx->state(d), NodeState::Deleted);
}

// Delete 10% and repair under each policy: the graph stays valid and
// reachable, and with exact locate every deleted node is fully bypassed.
// Recall is printed, not asserted against lazy-only: which is better is a
// research result (measured on SIFT100K by bgr_delete_check), not a contract.
TEST(Repair, TenPercentDeleteUnderEachPolicy) {
  auto data = tutil::make_data(5000, 24, 25);
  auto queries = tutil::make_data(200, 24, 26);
  std::vector<uint32_t> live_rows;
  for (uint32_t i = 0; i < data.n; ++i)
    if (i % 10 != 0) live_rows.push_back(i);
  auto gt = brute_force_knn(data, &live_rows, queries, 10, 4);

  double lazy_recall = 0;
  {
    auto idx = tutil::build_index(data, data.n, data.n + 1);
    for (uint32_t i = 0; i < data.n; i += 10) idx->mark_deleted(idx->slot_of_label(i));
    lazy_recall = mean_recall(*idx, queries, gt, 40);
  }
  for (auto pol : {RouterPolicy::CheapOnly, RouterPolicy::CarefulOnly, RouterPolicy::Routed}) {
    for (auto mode : {LocateMode::Local, LocateMode::Exact}) {
      auto idx = tutil::build_index(data, data.n, data.n + 1);
      RepairConfig cfg;
      cfg.policy = pol;
      cfg.locate = mode;
      cfg.wolverine = {12, 24};
      Repairer rep(*idx, cfg);
      for (uint32_t i = 0; i < data.n; i += 10) {
        const NodeId d = idx->slot_of_label(i);
        idx->mark_deleted(d);
        rep.repair({d, 0, 0, Lane::Urgent});
      }
      auto inv = idx->check_invariants(true);
      EXPECT_TRUE(inv.ok) << to_string(pol) << ": " << inv.first_error;
      if (mode == LocateMode::Exact) {
        // Exact locate bypasses every deleted node completely.
        EXPECT_EQ(idx->count_state(NodeState::Deleted), 0u);
        EXPECT_EQ(idx->count_state(NodeState::Repaired), 0u) << to_string(pol);
      }
      const double r = mean_recall(*idx, queries, gt, 40);
      std::printf("[10%% delete] %-12s locate=%-5s recall %.4f (lazy %.4f) unreachable %llu\n",
                  to_string(pol).c_str(), mode == LocateMode::Exact ? "exact" : "local", r, lazy_recall,
                  static_cast<unsigned long long>(idx->count_unreachable_live()));
      EXPECT_GT(r, 0.7) << to_string(pol);  // sanity: the graph still searches
      EXPECT_EQ(idx->count_unreachable_live(), 0u) << to_string(pol);
    }
  }
}
