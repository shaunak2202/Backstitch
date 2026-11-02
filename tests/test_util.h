#pragma once
#include <memory>
#include <vector>

#include "bgr/common.h"
#include "bgr/dataset_io.h"
#include "bgr/index.h"

namespace bgr::tutil {

// Gaussian blobs: clustered enough that graph search behaves like on real data.
inline Matrix<float> make_data(uint32_t n, uint32_t dim, uint64_t seed, uint32_t clusters = 20) {
  Rng rng(seed);
  Matrix<float> centers;
  centers.n = clusters;
  centers.dim = dim;
  centers.data.resize(static_cast<size_t>(clusters) * dim);
  for (auto& x : centers.data) x = static_cast<float>(rng.normal() * 10.0);
  Matrix<float> m;
  m.n = n;
  m.dim = dim;
  m.data.resize(static_cast<size_t>(n) * dim);
  for (uint32_t i = 0; i < n; ++i) {
    const uint32_t c = static_cast<uint32_t>(rng.below(clusters));
    for (uint32_t j = 0; j < dim; ++j) m.row(i)[j] = centers.row(c)[j] + static_cast<float>(rng.normal());
  }
  return m;
}

inline IndexParams small_params(uint32_t dim, uint32_t capacity) {
  IndexParams p;
  p.dim = dim;
  p.capacity = capacity;
  p.R = 24;
  p.R_relaxed = 25;
  p.L_build = 50;
  p.alpha = 1.2f;
  return p;
}

inline std::unique_ptr<Index> build_index(const Matrix<float>& data, uint32_t n_build, uint32_t capacity,
                                          uint32_t threads = 4, uint64_t seed = 7) {
  auto idx = std::make_unique<Index>(small_params(data.dim, capacity));
  idx->reserve_labels(data.n);
  std::vector<uint32_t> labels(n_build);
  for (uint32_t i = 0; i < n_build; ++i) labels[i] = i;
  idx->build(data.data.data(), labels.data(), n_build, threads, seed);
  return idx;
}

}  // namespace bgr::tutil
