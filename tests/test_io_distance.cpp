#include <gtest/gtest.h>

#include <cstdio>
#include <filesystem>

#include "bgr/dataset_io.h"
#include "bgr/distance.h"
#include "bgr/groundtruth.h"
#include "test_util.h"

using namespace bgr;

namespace {
std::string tmp_path(const std::string& name) {
  return (std::filesystem::temp_directory_path() / ("bgr_test_" + name)).string();
}
}  // namespace

TEST(Distance, MatchesScalarForManyDims) {
  Rng rng(1);
  for (uint32_t dim : {1u, 3u, 15u, 16u, 17u, 96u, 100u, 128u, 960u}) {
    std::vector<float> a(dim), b(dim);
    for (uint32_t i = 0; i < dim; ++i) {
      a[i] = static_cast<float>(rng.normal());
      b[i] = static_cast<float>(rng.normal());
    }
    const float fast = l2sq(a.data(), b.data(), dim);
    const float ref = l2sq_scalar(a.data(), b.data(), dim);
    EXPECT_NEAR(fast, ref, 1e-4f * (1.0f + ref)) << "dim " << dim;
    EXPECT_EQ(l2sq(a.data(), a.data(), dim), 0.0f);
  }
}

TEST(DatasetIO, FvecsRoundTrip) {
  auto m = tutil::make_data(37, 12, 3);
  const auto p = tmp_path("a.fvecs");
  write_fvecs(p, m);
  auto r = read_fvecs(p);
  EXPECT_EQ(r.n, m.n);
  EXPECT_EQ(r.dim, m.dim);
  EXPECT_EQ(r.data, m.data);
  auto r5 = read_vectors(p, 5);
  EXPECT_EQ(r5.n, 5u);
  std::filesystem::remove(p);
}

TEST(DatasetIO, FbinRoundTripAndTruncatedFile) {
  auto m = tutil::make_data(20, 8, 4);
  const auto p = tmp_path("a.fbin");
  write_fbin(p, m);
  EXPECT_EQ(read_fbin(p).data, m.data);
  // Simulate a range download: header says 20 rows, only 7 present.
  std::filesystem::resize_file(p, 8 + 7 * 8 * sizeof(float));
  auto r = read_fbin(p);
  EXPECT_EQ(r.n, 7u);
  std::filesystem::remove(p);
}

TEST(DatasetIO, IvecsIbinRoundTrip) {
  Matrix<int32_t> m;
  m.n = 4;
  m.dim = 3;
  m.data = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
  const auto p1 = tmp_path("a.ivecs"), p2 = tmp_path("a.ibin");
  write_ivecs(p1, m);
  write_ibin(p2, m);
  EXPECT_EQ(read_int_vectors(p1).data, m.data);
  EXPECT_EQ(read_int_vectors(p2).data, m.data);
  std::filesystem::remove(p1);
  std::filesystem::remove(p2);
}

TEST(DatasetIO, BvecsConvertsToFloat) {
  const auto p = tmp_path("a.bvecs");
  FILE* f = std::fopen(p.c_str(), "wb");
  ASSERT_TRUE(f);
  const int32_t d = 4;
  const uint8_t rows[2][4] = {{0, 1, 2, 255}, {9, 8, 7, 6}};
  for (auto& r : rows) {
    std::fwrite(&d, 4, 1, f);
    std::fwrite(r, 1, 4, f);
  }
  std::fclose(f);
  auto m = read_vectors(p);
  ASSERT_EQ(m.n, 2u);
  EXPECT_EQ(m.row(0)[3], 255.0f);
  EXPECT_EQ(m.row(1)[0], 9.0f);
  std::filesystem::remove(p);
}

TEST(GroundTruth, BruteForceMatchesNaiveAndRespectsSubset) {
  auto base = tutil::make_data(500, 16, 5);
  auto queries = tutil::make_data(23, 16, 6);
  auto gt = brute_force_knn(base, nullptr, queries, 10, 3);
  for (uint32_t q = 0; q < queries.n; ++q) {
    std::vector<std::pair<float, int32_t>> all;
    for (uint32_t i = 0; i < base.n; ++i)
      all.push_back({l2sq(queries.row(q), base.row(i), 16), static_cast<int32_t>(i)});
    std::sort(all.begin(), all.end());
    for (uint32_t j = 0; j < 10; ++j) EXPECT_EQ(gt.row(q)[j], all[j].second);
  }
  // Live-set subset: only even rows.
  std::vector<uint32_t> even;
  for (uint32_t i = 0; i < base.n; i += 2) even.push_back(i);
  auto gt2 = brute_force_knn(base, &even, queries, 10, 2);
  for (int32_t v : gt2.data) EXPECT_EQ(v % 2, 0);
}

TEST(GroundTruth, RecallAtK) {
  const int32_t gt[3] = {1, 2, 3};
  EXPECT_DOUBLE_EQ(recall_at_k({1, 2, 3}, gt, 3), 1.0);
  EXPECT_DOUBLE_EQ(recall_at_k({3, 9, 8}, gt, 3), 1.0 / 3);
  EXPECT_DOUBLE_EQ(recall_at_k({}, gt, 3), 0.0);
}
