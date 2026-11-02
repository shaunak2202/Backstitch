#pragma once
#include <cstdint>
#include <vector>

#include "bgr/dataset_io.h"

namespace bgr {

// Exact k nearest neighbors by brute force (squared L2). `rows` selects the
// base rows that form the live set (nullptr = all rows); results are returned
// as base row indices, sorted by distance, ties broken by the smaller index.
// Queries are processed in blocks so each base row is read once per block.
Matrix<int32_t> brute_force_knn(const Matrix<float>& base, const std::vector<uint32_t>* rows,
                                const Matrix<float>& queries, uint32_t k, uint32_t threads);

// |result ∩ gt[0:k)| / k, the k-recall@k of Wolverine §2.2 and CONDA §5.1.4.
double recall_at_k(const std::vector<uint32_t>& result, const int32_t* gt, uint32_t k);

}  // namespace bgr
