#include <gtest/gtest.h>

#include <filesystem>
#include <thread>

#include "bgr/groundtruth.h"
#include "bgr/index.h"
#include "test_util.h"

using namespace bgr;

namespace {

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

TEST(Index, StaticBuildHasHighRecallAndValidGraph) {
  auto data = tutil::make_data(3000, 24, 11);
  auto queries = tutil::make_data(100, 24, 12);
  auto idx = tutil::build_index(data, data.n, data.n + 1);
  auto rep = idx->check_invariants(true);
  EXPECT_TRUE(rep.ok) << rep.first_error;
  EXPECT_EQ(idx->count_unreachable_live(), 0u);
  auto gt = brute_force_knn(data, nullptr, queries, 10, 4);
  EXPECT_GT(mean_recall(*idx, queries, gt, 64), 0.95);
  // Out-degree of every node is at most R' and the start node is never returned.
  SearchScratch s(idx->capacity());
  std::vector<uint32_t> res;
  idx->search(idx->vec(kStartNode), 10, 32, s, res);
  for (uint32_t lab : res) EXPECT_NE(lab, kNoLabel);
}

TEST(Index, BuildIsDeterministicSingleThreaded) {
  auto data = tutil::make_data(400, 8, 2);
  auto a = tutil::build_index(data, data.n, data.n + 1, 1, 99);
  auto b = tutil::build_index(data, data.n, data.n + 1, 1, 99);
  std::vector<NodeId> na, nb;
  for (NodeId u = 0; u < a->size(); ++u) {
    a->copy_neighbors(u, na);
    b->copy_neighbors(u, nb);
    ASSERT_EQ(na, nb) << "node " << u;
  }
}

TEST(Index, InsertKeepsRecallAndInvariants) {
  auto data = tutil::make_data(3000, 24, 13);
  auto queries = tutil::make_data(100, 24, 14);
  auto idx = tutil::build_index(data, 2000, data.n + 1);
  SearchScratch s(idx->capacity());
  PruneScratch ps;
  for (uint32_t i = 2000; i < 3000; ++i) idx->insert(i, data.row(i), s, ps);
  auto rep = idx->check_invariants(true);
  EXPECT_TRUE(rep.ok) << rep.first_error;
  auto gt = brute_force_knn(data, nullptr, queries, 10, 4);
  EXPECT_GT(mean_recall(*idx, queries, gt, 64), 0.93);
  for (uint32_t i = 2000; i < 3000; ++i) EXPECT_NE(idx->slot_of_label(i), kInvalidId);
}

TEST(Index, DeletedNodesAreHiddenAtOnceButStillRoute) {
  auto data = tutil::make_data(2000, 16, 15);
  auto idx = tutil::build_index(data, data.n, data.n + 1);
  SearchScratch s(idx->capacity());
  std::vector<uint32_t> res;
  // Query for row 5 exactly: it is its own nearest neighbor.
  idx->search(data.row(5), 10, 40, s, res);
  ASSERT_FALSE(res.empty());
  EXPECT_EQ(res[0], 5u);
  const NodeId slot = idx->slot_of_label(5);
  std::vector<NodeId> before;
  idx->copy_neighbors(slot, before);
  ASSERT_TRUE(idx->mark_deleted(slot));
  EXPECT_FALSE(idx->mark_deleted(slot));        // second delete is a no-op
  EXPECT_FALSE(idx->mark_deleted(kStartNode));  // the start node is never deleted
  idx->search(data.row(5), 10, 40, s, res);
  for (uint32_t lab : res) EXPECT_NE(lab, 5u);
  // The graph is untouched: still routable through the deleted node.
  std::vector<NodeId> after;
  idx->copy_neighbors(slot, after);
  EXPECT_EQ(before, after);
  SearchStats st;
  idx->greedy_search(data.row(5), 40, s, &st);
  EXPECT_GE(st.tombstoned_expanded, 1u);
  auto rep = idx->check_invariants(true);
  EXPECT_TRUE(rep.ok) << rep.first_error;
  for (NodeId w : before) EXPECT_GE(idx->in_degree(w) - idx->live_in_degree(w), 1);
}

TEST(Index, InsertNeverLinksToDeletedNodes) {
  auto data = tutil::make_data(1200, 16, 16);
  auto idx = tutil::build_index(data, 1000, data.n + 1);
  for (uint32_t i = 0; i < 1000; i += 3) idx->mark_deleted(idx->slot_of_label(i));
  SearchScratch s(idx->capacity());
  PruneScratch ps;
  std::vector<NodeId> nb;
  for (uint32_t i = 1000; i < 1200; ++i) {
    const NodeId p = idx->insert(i, data.row(i), s, ps);
    idx->copy_neighbors(p, nb);
    for (NodeId w : nb) EXPECT_EQ(idx->state(w), NodeState::Live);
  }
  EXPECT_TRUE(idx->check_invariants(true).ok);
}

TEST(Index, SaveLoadRoundTrip) {
  auto data = tutil::make_data(800, 16, 17);
  auto idx = tutil::build_index(data, 700, data.n + 1);
  idx->mark_deleted(idx->slot_of_label(3));
  const auto p = (std::filesystem::temp_directory_path() / "bgr_test_index.bin").string();
  idx->save(p);
  auto r = Index::load(p, data.n + 1);
  EXPECT_EQ(r->size(), idx->size());
  EXPECT_EQ(r->capacity(), data.n + 1);
  EXPECT_EQ(r->state(idx->slot_of_label(3)), NodeState::Deleted);
  std::vector<NodeId> a, b;
  for (NodeId u = 0; u < idx->size(); ++u) {
    idx->copy_neighbors(u, a);
    r->copy_neighbors(u, b);
    ASSERT_EQ(a, b);
    ASSERT_EQ(idx->in_degree(u), r->in_degree(u));
    ASSERT_EQ(idx->live_in_degree(u), r->live_in_degree(u));
  }
  EXPECT_EQ(r->slot_of_label(10), idx->slot_of_label(10));
  // Can keep inserting after load.
  SearchScratch s(r->capacity());
  PruneScratch ps;
  r->insert(750, data.row(750), s, ps);
  EXPECT_TRUE(r->check_invariants(true).ok);
  std::filesystem::remove(p);
}

TEST(Index, ConcurrentInsertSearchDeleteSmoke) {
  auto data = tutil::make_data(4000, 16, 18);
  auto idx = tutil::build_index(data, 2000, data.n + 1);
  std::atomic<bool> stop{false};
  std::vector<std::thread> th;
  for (int t = 0; t < 2; ++t)
    th.emplace_back([&, t] {
      SearchScratch s(idx->capacity());
      std::vector<uint32_t> res;
      uint32_t q = static_cast<uint32_t>(t);
      while (!stop.load()) {
        idx->search(data.row(q % 2000), 10, 32, s, res);
        q += 7;
      }
    });
  for (int t = 0; t < 2; ++t)
    th.emplace_back([&, t] {
      SearchScratch s(idx->capacity());
      PruneScratch ps;
      for (uint32_t i = 2000 + static_cast<uint32_t>(t); i < 4000; i += 2) idx->insert(i, data.row(i), s, ps);
    });
  th.emplace_back([&] {
    for (uint32_t i = 0; i < 2000; i += 5) idx->mark_deleted(idx->slot_of_label(i));
  });
  for (size_t i = 2; i < th.size(); ++i) th[i].join();
  stop = true;
  th[0].join();
  th[1].join();
  auto rep = idx->check_invariants(true);
  EXPECT_TRUE(rep.ok) << rep.first_error;
}

TEST(RWSpinLock, LockSetLocksInAscendingOrderAndExcludes) {
  std::unique_ptr<RWSpinLock[]> locks(new RWSpinLock[8]);
  int counter = 0;
  std::vector<std::thread> th;
  for (int t = 0; t < 4; ++t)
    th.emplace_back([&, t] {
      for (int i = 0; i < 2000; ++i) {
        std::vector<uint32_t> ids = {static_cast<uint32_t>((t * 3 + i) % 8), static_cast<uint32_t>((t + i) % 8),
                                     0u};
        LockSet<std::unique_ptr<RWSpinLock[]>> ls(locks, ids);
        ASSERT_TRUE(std::is_sorted(ls.ids().begin(), ls.ids().end()));
        ++counter;  // every set includes lock 0, so this is exclusive
      }
    });
  for (auto& t : th) t.join();
  EXPECT_EQ(counter, 8000);
}
