#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "bgr/dataset_io.h"

namespace bgr {

enum class Workload : uint8_t { RandomChurn = 0, Replacement = 1, Drifting = 2 };
Workload parse_workload(const std::string& s);
std::string to_string(Workload w);

enum class OpType : uint8_t { Insert = 0, Delete = 1 };
struct TraceOp {
  OpType type;
  uint32_t label;
};

// A deterministic update trace (docs/design.md §11). Labels are fresh for
// every insert. label_src[label] says where the label's vector comes from:
// values < base_n are base rows; others are extra[label_src - base_n].
struct Trace {
  Workload workload = Workload::RandomChurn;
  uint64_t seed = 0;
  uint32_t base_n = 0;  // rows of the base file the trace was made for
  uint32_t dim = 0;
  std::vector<uint32_t> initial;  // labels present at round 0
  std::vector<uint32_t> label_src;
  Matrix<float> extra;  // synthetic vectors (replacement variants)
  std::vector<std::vector<TraceOp>> rounds;

  uint32_t num_labels() const { return static_cast<uint32_t>(label_src.size()); }
  uint64_t total_inserts() const;
  const float* vector_of(const Matrix<float>& base, uint32_t label) const {
    const uint32_t s = label_src[label];
    return s < base_n ? base.row(s) : extra.row(s - base_n);
  }
  // Live labels after applying rounds [1, r] (r = 0: the initial set).
  std::vector<std::vector<uint32_t>> live_sets() const;

  void save(const std::string& path) const;
  static Trace load(const std::string& path);
};

struct TraceParams {
  Workload workload = Workload::RandomChurn;
  uint64_t seed = 42;
  uint32_t rounds = 50;
  double init_frac = 0.9;     // churn/replacement: initial share of the base
  double update_frac = 0.01;  // per round: delete and insert this share of the live set
  // replacement: variant = x + N(0, sigma²) with sigma chosen so that
  // ||variant - x|| ≈ rho · (median nearest-neighbor distance in the base)
  double rho = 0.5;
  // replacement (paired mode): if variant_file is non-empty, read pre-computed
  // variant vectors from this .fbin file instead of generating Gaussian noise.
  // variant_map is a JSON file mapping base row index → [variant row indices].
  std::string variant_file;
  std::string variant_map;
  // drifting: k-means clusters in time order; a window of window_frac of the
  // base slides by update_frac of the window per round
  uint32_t clusters = 64;
  double window_frac = 0.5;
};

// Generates a trace for `base`. Same params and base => identical trace.
Trace generate_trace(const Matrix<float>& base, const TraceParams& p);

// Base rows plus extra vectors, row-aligned with label_src values.
Matrix<float> combined_vectors(const Matrix<float>& base, const Trace& t);

// Exact k-NN *labels* over the live set after every round (rule 5), for rounds
// 0..R. Row r * queries.n + q holds query q's answer after round r.
// Incremental: each query keeps an exact top-M prefix of the live set; inserts
// are merged, deletes are removed, and a query is recomputed from scratch only
// when fewer than k remain. Equal to brute force at every round (tested).
Matrix<int32_t> trace_ground_truth(const Matrix<float>& base, const Trace& t, const Matrix<float>& queries, uint32_t k,
                                   uint32_t threads, uint32_t M = 100);

}  // namespace bgr
