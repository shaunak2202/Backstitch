#include <gtest/gtest.h>

#include "bgr/index.h"
#include "test_util.h"

using namespace bgr;

namespace {
// A 2-D index with hand-placed points.
std::unique_ptr<Index> points2d(const std::vector<std::pair<float, float>>& pts) {
  IndexParams p;
  p.dim = 2;
  p.capacity = static_cast<uint32_t>(pts.size()) + 1;
  p.R = 8;
  p.R_relaxed = 9;
  auto idx = std::make_unique<Index>(p);
  idx->reserve_labels(static_cast<uint32_t>(pts.size()));
  Matrix<float> m;
  m.n = static_cast<uint32_t>(pts.size());
  m.dim = 2;
  for (auto& [x, y] : pts) {
    m.data.push_back(x);
    m.data.push_back(y);
  }
  std::vector<uint32_t> labels(m.n);
  for (uint32_t i = 0; i < m.n; ++i) labels[i] = i;
  idx->build(m.data.data(), labels.data(), m.n, 1, 1);
  return idx;
}
}  // namespace

// Slots are label + 1 (slot 0 is the start node).
TEST(RobustPrune, OccludesCollinearPoints) {
  // p at origin; a at (1,0); b at (2,0) is behind a; c at (0,1) is another direction.
  auto idx = points2d({{0, 0}, {1, 0}, {2, 0}, {0, 1}});
  PruneScratch s;
  std::vector<NodeId> out;
  robust_prune(*idx, 1, {2, 3, 4}, 1.0f, 8, out, s);
  EXPECT_EQ(out, (std::vector<NodeId>{2, 4}));  // b occluded by a
  // With a large alpha, b at distance 2 is kept only if alpha·d(a,b) > d(p,b):
  // alpha=2.5: 2.5·1 = 2.5 > 2, so b survives.
  robust_prune(*idx, 1, {2, 3, 4}, 2.5f, 8, out, s);
  EXPECT_EQ(out.size(), 3u);
}

TEST(RobustPrune, RespectsDegreeBoundSelfAndDuplicates) {
  auto idx = points2d({{0, 0}, {1, 0}, {0, 1}, {-1, 0}, {0, -1}, {5, 5}});
  PruneScratch s;
  std::vector<NodeId> out;
  robust_prune(*idx, 1, {1, 2, 2, 3, 4, 5, 6}, 1.2f, 2, out, s);
  EXPECT_EQ(out.size(), 2u);
  for (NodeId v : out) EXPECT_NE(v, 1u);
}

TEST(EdgeTrim, StrictInequalityKeepsEquidistantPoints) {
  // p=(0,0), a=(1,0), b=(1,1): d(b,a)=1 < d(b,p)=sqrt2 -> b trimmed.
  // c=(2,0)... d(c,a)=1 < d(c,p)=2 -> trimmed.
  auto idx = points2d({{0, 0}, {1, 0}, {1, 1}, {2, 0}, {-1, 0}});
  PruneScratch s;
  std::vector<NodeId> out;
  edge_trim(*idx, 1, {2, 3, 4, 5}, 8, out, s);
  EXPECT_EQ(out, (std::vector<NodeId>{2, 5}));
}
