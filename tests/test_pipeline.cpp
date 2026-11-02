#include <gtest/gtest.h>

#include "bgr/pipeline/engine.h"
#include "test_util.h"

using namespace bgr;

namespace {

EngineConfig cfg_for(Version v, TriggerKind t, uint32_t workers = 2) {
  EngineConfig c;
  c.version = v;
  c.trigger = t;
  c.workers = workers;
  c.repair.wolverine = {8, 16};
  return c;
}

}  // namespace

TEST(Engine, LazyOnlyNeverRepairs) {
  auto data = tutil::make_data(1500, 16, 31);
  auto idx = tutil::build_index(data, data.n, data.n + 1);
  Engine e(*idx, cfg_for(Version::LazyOnly, TriggerKind::EveryDelete));
  for (uint32_t i = 0; i < 100; ++i) EXPECT_TRUE(e.remove(i, 0));
  EXPECT_FALSE(e.remove(0, 0));  // already deleted
  e.wait_idle();
  EXPECT_EQ(e.backlog(), 100u);
  EXPECT_EQ(e.repairs_done(), 0u);
  EXPECT_EQ(idx->count_state(NodeState::Deleted), 100u);
}

TEST(Engine, InlineRepairsBeforeReturning) {
  auto data = tutil::make_data(1500, 16, 32);
  auto idx = tutil::build_index(data, data.n, data.n + 1);
  Engine e(*idx, cfg_for(Version::Inline, TriggerKind::EveryDelete));
  for (uint32_t i = 0; i < 100; ++i) {
    e.remove(i, 0);
    EXPECT_EQ(e.backlog(), 0u);
    EXPECT_NE(idx->state(idx->slot_of_label(i)), NodeState::Deleted);
  }
  EXPECT_EQ(e.take_records().size(), 100u);
  EXPECT_TRUE(idx->check_invariants(true).ok);
}

TEST(Engine, BackgroundDrainsQueue) {
  auto data = tutil::make_data(3000, 16, 33);
  auto idx = tutil::build_index(data, data.n, data.n + 1);
  Engine e(*idx, cfg_for(Version::Background, TriggerKind::EveryDelete, 3));
  for (uint32_t i = 0; i < 300; ++i) e.remove(i, 0);
  e.wait_idle();
  EXPECT_EQ(e.backlog(), 0u);
  auto recs = e.take_records();
  EXPECT_EQ(recs.size(), 300u);
  for (const auto& r : recs) {
    EXPECT_LT(r.thread, 3u);
    EXPECT_GE(r.dequeue_ns, r.job.enqueue_ns);
  }
  e.stop(true);
  auto inv = idx->check_invariants(true);
  EXPECT_TRUE(inv.ok) << inv.first_error;
}

TEST(Engine, BacklogTriggerReleasesInBatches) {
  auto data = tutil::make_data(1500, 16, 34);
  auto idx = tutil::build_index(data, data.n, data.n + 1);
  auto c = cfg_for(Version::Inline, TriggerKind::Backlog);
  c.backlog_limit = 25;
  Engine e(*idx, c);
  for (uint32_t i = 0; i < 24; ++i) e.remove(i, 0);
  EXPECT_EQ(e.repairs_done(), 0u);
  EXPECT_EQ(e.parked(), 24u);
  e.remove(24, 0);  // the 25th delete pays for the batch
  EXPECT_EQ(e.repairs_done(), 25u);
  EXPECT_EQ(e.parked(), 0u);
  for (uint32_t i = 25; i < 30; ++i) e.remove(i, 0);
  e.flush_parked(0);
  EXPECT_EQ(e.repairs_done(), 30u);
}

TEST(Engine, InDegreeTriggerDefersSafeDeletes) {
  auto data = tutil::make_data(2000, 16, 35);
  auto idx = tutil::build_index(data, data.n, data.n + 1);
  auto c = cfg_for(Version::Inline, TriggerKind::InDegree);
  c.defer_limit = 0;  // pure form: deferred deletes wait for flush
  Engine e(*idx, c);
  uint64_t urgent = 0;
  for (uint32_t i = 0; i < 200; ++i) {
    const uint64_t before = e.repairs_done();
    e.remove(i, 0);
    urgent += e.repairs_done() - before;
  }
  EXPECT_EQ(urgent + e.parked(), 200u);
  EXPECT_GT(e.parked(), 0u);  // with R=24 and tau=3 most deletes are safe
  for (const auto& r : e.take_records()) EXPECT_LE(r.out.risk, static_cast<int32_t>(e.tau_trig()));
  e.flush_parked(0);
  EXPECT_EQ(e.backlog(), 0u);
}

TEST(Engine, RebuildFromLiveDropsTombstones) {
  auto data = tutil::make_data(1500, 16, 36);
  auto idx = tutil::build_index(data, data.n, data.n + 1);
  for (uint32_t i = 0; i < 1500; i += 4) idx->mark_deleted(idx->slot_of_label(i));
  auto fresh = rebuild_from_live(*idx, 4, 1);
  EXPECT_EQ(fresh->live_nodes().size(), idx->live_nodes().size());
  EXPECT_EQ(fresh->count_state(NodeState::Deleted), 0u);
  EXPECT_EQ(fresh->slot_of_label(0), kInvalidId);
  EXPECT_NE(fresh->slot_of_label(1), kInvalidId);
  EXPECT_TRUE(fresh->check_invariants(true).ok);
  EXPECT_EQ(fresh->count_unreachable_live(), 0u);
}

TEST(Engine, ParsesNames) {
  EXPECT_EQ(parse_version("background"), Version::Background);
  EXPECT_EQ(parse_trigger("indegree"), TriggerKind::InDegree);
  EXPECT_THROW(parse_version("x"), std::invalid_argument);
  EXPECT_EQ(to_string(Version::Rebuild), "rebuild");
}
