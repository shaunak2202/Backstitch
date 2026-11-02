#include "bgr/groundtruth.h"

#include <algorithm>
#include <atomic>
#include <thread>

#include "bgr/distance.h"

namespace bgr {

namespace {

struct TopK {
  // Sorted ascending by (dist, row); size <= k.
  std::vector<std::pair<float, int32_t>> v;
  uint32_t k = 0;
  void push(float d, int32_t row) {
    if (v.size() == k && !(d < v.back().first || (d == v.back().first && row < v.back().second))) return;
    auto it = std::lower_bound(v.begin(), v.end(), std::make_pair(d, row));
    v.insert(it, {d, row});
    if (v.size() > k) v.pop_back();
  }
};

}  // namespace

Matrix<int32_t> brute_force_knn(const Matrix<float>& base, const std::vector<uint32_t>* rows,
                                const Matrix<float>& queries, uint32_t k, uint32_t threads) {
  const uint32_t dim = base.dim;
  const uint32_t nrows = rows ? static_cast<uint32_t>(rows->size()) : base.n;
  Matrix<int32_t> out;
  out.n = queries.n;
  out.dim = k;
  out.data.assign(static_cast<size_t>(queries.n) * k, -1);
  if (threads == 0) threads = 1;

  constexpr uint32_t kQBlock = 32;
  std::atomic<uint32_t> next{0};
  auto worker = [&] {
    std::vector<TopK> tops(kQBlock);
    for (;;) {
      const uint32_t q0 = next.fetch_add(kQBlock);
      if (q0 >= queries.n) break;
      const uint32_t q1 = std::min(queries.n, q0 + kQBlock);
      for (auto& t : tops) {
        t.v.clear();
        t.k = k;
      }
      for (uint32_t r = 0; r < nrows; ++r) {
        const uint32_t row = rows ? (*rows)[r] : r;
        const float* x = base.row(row);
        for (uint32_t q = q0; q < q1; ++q) tops[q - q0].push(l2sq(queries.row(q), x, dim), static_cast<int32_t>(row));
      }
      for (uint32_t q = q0; q < q1; ++q) {
        const auto& t = tops[q - q0].v;
        for (size_t i = 0; i < t.size(); ++i) out.row(q)[i] = t[i].second;
      }
    }
  };
  std::vector<std::thread> pool;
  for (uint32_t t = 0; t < threads; ++t) pool.emplace_back(worker);
  for (auto& th : pool) th.join();
  return out;
}

double recall_at_k(const std::vector<uint32_t>& result, const int32_t* gt, uint32_t k) {
  uint32_t hit = 0;
  const size_t n = std::min<size_t>(result.size(), k);
  for (size_t i = 0; i < n; ++i)
    for (uint32_t j = 0; j < k; ++j)
      if (gt[j] >= 0 && static_cast<uint32_t>(gt[j]) == result[i]) {
        ++hit;
        break;
      }
  return static_cast<double>(hit) / k;
}

}  // namespace bgr
