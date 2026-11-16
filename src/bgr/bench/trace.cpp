#include "bgr/bench/trace.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <numeric>
#include <stdexcept>
#include <thread>
#include <unordered_set>

#include <nlohmann/json.hpp>

#include "bgr/common.h"
#include "bgr/distance.h"

namespace bgr {

Workload parse_workload(const std::string& s) {
  if (s == "random_churn") return Workload::RandomChurn;
  if (s == "replacement") return Workload::Replacement;
  if (s == "drifting") return Workload::Drifting;
  throw std::invalid_argument("unknown workload: " + s);
}

std::string to_string(Workload w) {
  switch (w) {
    case Workload::RandomChurn: return "random_churn";
    case Workload::Replacement: return "replacement";
    case Workload::Drifting: return "drifting";
  }
  return "?";
}

uint64_t Trace::total_inserts() const {
  uint64_t n = 0;
  for (const auto& r : rounds)
    for (const auto& op : r) n += op.type == OpType::Insert;
  return n;
}

std::vector<std::vector<uint32_t>> Trace::live_sets() const {
  std::vector<uint8_t> live(num_labels(), 0);
  for (uint32_t l : initial) live[l] = 1;
  std::vector<std::vector<uint32_t>> out;
  auto snapshot = [&] {
    std::vector<uint32_t> s;
    for (uint32_t l = 0; l < live.size(); ++l)
      if (live[l]) s.push_back(l);
    out.push_back(std::move(s));
  };
  snapshot();
  for (const auto& r : rounds) {
    for (const auto& op : r) live[op.label] = op.type == OpType::Insert ? 1 : 0;
    snapshot();
  }
  return out;
}

namespace {

void shuffle(std::vector<uint32_t>& v, Rng& rng) {
  for (size_t i = v.size(); i > 1; --i) std::swap(v[i - 1], v[rng.below(i)]);
}

// Random interleaving of a round's deletes and inserts (seeded).
std::vector<TraceOp> interleave(const std::vector<uint32_t>& dels, const std::vector<uint32_t>& ins, Rng& rng) {
  std::vector<TraceOp> ops;
  size_t i = 0, j = 0;
  while (i < dels.size() || j < ins.size()) {
    const size_t left_d = dels.size() - i, left_i = ins.size() - j;
    if (left_i == 0 || (left_d > 0 && rng.below(left_d + left_i) < left_d))
      ops.push_back({OpType::Delete, dels[i++]});
    else
      ops.push_back({OpType::Insert, ins[j++]});
  }
  return ops;
}

// Removes `count` random entries from `live` (swap-remove) and returns them.
std::vector<uint32_t> take_random(std::vector<uint32_t>& live, size_t count, Rng& rng) {
  std::vector<uint32_t> out;
  for (size_t k = 0; k < count && !live.empty(); ++k) {
    const size_t i = static_cast<size_t>(rng.below(live.size()));
    out.push_back(live[i]);
    live[i] = live.back();
    live.pop_back();
  }
  return out;
}

Trace random_churn(const Matrix<float>& base, const TraceParams& p, Rng& rng) {
  Trace t;
  std::vector<uint32_t> perm(base.n);
  std::iota(perm.begin(), perm.end(), 0u);
  shuffle(perm, rng);
  const uint32_t n0 = static_cast<uint32_t>(p.init_frac * base.n);
  std::vector<uint32_t> live;
  for (uint32_t i = 0; i < n0; ++i) {
    t.label_src.push_back(perm[i]);
    t.initial.push_back(i);
    live.push_back(i);
  }
  // Pool of rows to insert: the unused rows, then deleted rows (oldest first),
  // each inserted under a fresh label (SPFresh/Wolverine re-insert deleted data).
  std::deque<uint32_t> pool(perm.begin() + n0, perm.end());
  const size_t per_round = std::max<size_t>(1, static_cast<size_t>(p.update_frac * n0));
  for (uint32_t r = 0; r < p.rounds; ++r) {
    auto dels = take_random(live, per_round, rng);
    std::vector<uint32_t> ins;
    for (size_t k = 0; k < per_round && !pool.empty(); ++k) {
      const uint32_t label = static_cast<uint32_t>(t.label_src.size());
      t.label_src.push_back(pool.front());
      pool.pop_front();
      ins.push_back(label);
    }
    for (uint32_t d : dels) pool.push_back(t.label_src[d]);  // recyclable after this round
    t.rounds.push_back(interleave(dels, ins, rng));
    live.insert(live.end(), ins.begin(), ins.end());
  }
  return t;
}

double median_nn_distance(const Matrix<float>& base, Rng& rng) {
  const uint32_t samples = std::min<uint32_t>(200, base.n);
  std::vector<double> d;
  for (uint32_t s = 0; s < samples; ++s) {
    const uint32_t i = static_cast<uint32_t>(rng.below(base.n));
    float best = INFINITY;
    for (uint32_t j = 0; j < base.n; ++j)
      if (j != i) best = std::min(best, l2sq(base.row(i), base.row(j), base.dim));
    d.push_back(std::sqrt(static_cast<double>(best)));
  }
  std::sort(d.begin(), d.end());
  return d[d.size() / 2];
}

// Load a JSON variant map: {"base_row": [variant_row, ...], ...}.
// Returns a vector indexed by base row, each entry is a list of variant row indices.
std::vector<std::vector<uint32_t>> load_variant_map(const std::string& path, uint32_t base_n) {
  std::ifstream f(path);
  if (!f) throw std::runtime_error("cannot open variant map: " + path);
  nlohmann::json j;
  f >> j;
  std::vector<std::vector<uint32_t>> map(base_n);
  for (auto& [key, val] : j.items()) {
    uint32_t base_row = static_cast<uint32_t>(std::stoul(key));
    if (base_row >= base_n) throw std::runtime_error("variant_map key " + key + " >= base_n " + std::to_string(base_n));
    for (auto& v : val) map[base_row].push_back(v.get<uint32_t>());
  }
  return map;
}

Trace replacement(const Matrix<float>& base, const TraceParams& p, Rng& rng) {
  Trace t;
  const uint32_t n0 = static_cast<uint32_t>(p.init_frac * base.n);
  std::vector<uint32_t> perm(base.n);
  std::iota(perm.begin(), perm.end(), 0u);
  shuffle(perm, rng);
  std::vector<uint32_t> live;
  for (uint32_t i = 0; i < n0; ++i) {
    t.label_src.push_back(perm[i]);
    t.initial.push_back(i);
    live.push_back(i);
  }

  const bool paired = !p.variant_file.empty();
  Matrix<float> variants;
  std::vector<std::vector<uint32_t>> vmap;
  std::vector<uint32_t> vmap_cursor;  // next unused variant per base row
  // Track each label's originating base row so that when a replacement is
  // itself replaced, we can still look up the right variant pool.
  std::vector<uint32_t> label_origin;  // label → base row (or -1 if none)

  if (paired) {
    variants = read_vectors(p.variant_file);
    if (variants.dim != base.dim)
      throw std::runtime_error("variant_file dim " + std::to_string(variants.dim) + " != base dim " +
                               std::to_string(base.dim));
    vmap = load_variant_map(p.variant_map, base.n);
    vmap_cursor.resize(base.n, 0);
  }

  // Initialize origin tracking: initial labels map to their base rows.
  if (paired) {
    label_origin.resize(t.label_src.size());
    for (uint32_t i = 0; i < n0; ++i) label_origin[i] = perm[i];
  }

  double sigma = 0;
  if (!paired) sigma = p.rho * median_nn_distance(base, rng) / std::sqrt(static_cast<double>(base.dim));

  t.extra.dim = base.dim;
  const size_t per_round = std::max<size_t>(1, static_cast<size_t>(p.update_frac * n0));
  for (uint32_t r = 0; r < p.rounds; ++r) {
    // Replace: delete a fact, insert its close variant right after it.
    auto victims = take_random(live, per_round, rng);
    std::vector<TraceOp> ops;
    for (uint32_t v : victims) {
      const uint32_t src = t.label_src[v];
      // In paired mode, look up the originating base row (survives replacement chains).
      const uint32_t base_row = paired ? label_origin[v] : (src < base.n ? src : static_cast<uint32_t>(-1));

      const uint32_t row = t.extra.n++;
      t.extra.data.resize(static_cast<size_t>(t.extra.n) * base.dim);
      float* y = t.extra.row(row);

      if (paired && base_row < base.n && !vmap[base_row].empty()) {
        // Paired mode: pick the next pre-computed variant for this base fact.
        uint32_t& cursor = vmap_cursor[base_row];
        uint32_t vidx = vmap[base_row][cursor % vmap[base_row].size()];
        cursor++;
        const float* vx = variants.row(vidx);
        std::memcpy(y, vx, base.dim * sizeof(float));
      } else {
        // Gaussian-noise fallback (or non-paired mode).
        const float* x = src < base.n ? base.row(src) : t.extra.row(src - base.n);
        for (uint32_t j = 0; j < base.dim; ++j) y[j] = x[j] + static_cast<float>(rng.normal() * sigma);
      }

      const uint32_t label = static_cast<uint32_t>(t.label_src.size());
      t.label_src.push_back(base.n + row);
      if (paired) label_origin.push_back(base_row);  // propagate origin through chain
      ops.push_back({OpType::Delete, v});
      ops.push_back({OpType::Insert, label});
      live.push_back(label);
    }
    t.rounds.push_back(std::move(ops));
  }
  return t;
}

// Lloyd's k-means on a sample, then assigns every row (seeded, deterministic).
std::vector<uint32_t> kmeans_assign(const Matrix<float>& base, uint32_t k, Rng& rng) {
  const uint32_t dim = base.dim;
  const uint32_t sample_n = std::min<uint32_t>(base.n, 20000);
  std::vector<uint32_t> sample(base.n);
  std::iota(sample.begin(), sample.end(), 0u);
  shuffle(sample, rng);
  sample.resize(sample_n);
  std::vector<float> c(static_cast<size_t>(k) * dim);
  for (uint32_t i = 0; i < k; ++i)
    std::memcpy(&c[static_cast<size_t>(i) * dim], base.row(sample[i]), sizeof(float) * dim);
  auto nearest = [&](const float* x) {
    uint32_t best = 0;
    float bd = INFINITY;
    for (uint32_t i = 0; i < k; ++i) {
      const float d = l2sq(x, &c[static_cast<size_t>(i) * dim], dim);
      if (d < bd) bd = d, best = i;
    }
    return best;
  };
  for (int iter = 0; iter < 15; ++iter) {
    std::vector<double> sum(static_cast<size_t>(k) * dim, 0.0);
    std::vector<uint32_t> cnt(k, 0);
    for (uint32_t s : sample) {
      const uint32_t a = nearest(base.row(s));
      ++cnt[a];
      for (uint32_t j = 0; j < dim; ++j) sum[static_cast<size_t>(a) * dim + j] += base.row(s)[j];
    }
    for (uint32_t i = 0; i < k; ++i)
      if (cnt[i])
        for (uint32_t j = 0; j < dim; ++j)
          c[static_cast<size_t>(i) * dim + j] = static_cast<float>(sum[static_cast<size_t>(i) * dim + j] / cnt[i]);
  }
  std::vector<uint32_t> assign(base.n);
  for (uint32_t i = 0; i < base.n; ++i) assign[i] = nearest(base.row(i));
  return assign;
}

Trace drifting(const Matrix<float>& base, const TraceParams& p, Rng& rng) {
  Trace t;
  // Time order: clusters in a seeded random order, rows within a cluster shuffled.
  const auto assign = kmeans_assign(base, p.clusters, rng);
  std::vector<uint32_t> corder(p.clusters);
  std::iota(corder.begin(), corder.end(), 0u);
  shuffle(corder, rng);
  std::vector<uint32_t> rank(p.clusters);
  for (uint32_t i = 0; i < p.clusters; ++i) rank[corder[i]] = i;
  std::vector<uint32_t> order(base.n);
  std::iota(order.begin(), order.end(), 0u);
  shuffle(order, rng);
  std::stable_sort(order.begin(), order.end(),
                   [&](uint32_t a, uint32_t b) { return rank[assign[a]] < rank[assign[b]]; });
  for (uint32_t row : order) t.label_src.push_back(row);  // label = time position

  const uint32_t w = static_cast<uint32_t>(p.window_frac * base.n);
  for (uint32_t i = 0; i < w; ++i) t.initial.push_back(i);
  const uint32_t step = std::max<uint32_t>(1, static_cast<uint32_t>(p.update_frac * w));
  uint32_t oldest = 0, next = w;
  for (uint32_t r = 0; r < p.rounds && next < base.n; ++r) {
    std::vector<uint32_t> dels, ins;
    for (uint32_t k = 0; k < step && next < base.n; ++k) {
      dels.push_back(oldest++);  // oldest deleted first
      ins.push_back(next++);     // newest topics arrive
    }
    t.rounds.push_back(interleave(dels, ins, rng));
  }
  return t;
}

constexpr char kMagic[8] = {'B', 'G', 'R', 'T', 'R', 'C', '0', '1'};

void w32(FILE* f, uint32_t v) {
  std::fwrite(&v, 4, 1, f);
}
uint32_t r32(FILE* f) {
  uint32_t v = 0;
  if (std::fread(&v, 4, 1, f) != 1) throw std::runtime_error("trace: short read");
  return v;
}

}  // namespace

Trace generate_trace(const Matrix<float>& base, const TraceParams& p) {
  Rng rng(p.seed);
  Trace t;
  switch (p.workload) {
    case Workload::RandomChurn: t = random_churn(base, p, rng); break;
    case Workload::Replacement: t = replacement(base, p, rng); break;
    case Workload::Drifting: t = drifting(base, p, rng); break;
  }
  t.workload = p.workload;
  t.seed = p.seed;
  t.base_n = base.n;
  t.dim = base.dim;
  t.extra.dim = base.dim;
  return t;
}

Matrix<float> combined_vectors(const Matrix<float>& base, const Trace& t) {
  Matrix<float> m;
  m.dim = base.dim;
  m.n = base.n + t.extra.n;
  m.data = base.data;
  m.data.insert(m.data.end(), t.extra.data.begin(), t.extra.data.end());
  return m;
}

void Trace::save(const std::string& path) const {
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) throw std::runtime_error("cannot write " + path);
  std::fwrite(kMagic, 1, 8, f);
  w32(f, static_cast<uint32_t>(workload));
  std::fwrite(&seed, 8, 1, f);
  w32(f, base_n);
  w32(f, dim);
  w32(f, static_cast<uint32_t>(initial.size()));
  std::fwrite(initial.data(), 4, initial.size(), f);
  w32(f, num_labels());
  std::fwrite(label_src.data(), 4, label_src.size(), f);
  w32(f, extra.n);
  std::fwrite(extra.data.data(), 4, extra.data.size(), f);
  w32(f, static_cast<uint32_t>(rounds.size()));
  for (const auto& r : rounds) {
    w32(f, static_cast<uint32_t>(r.size()));
    for (const auto& op : r) {
      w32(f, static_cast<uint32_t>(op.type));
      w32(f, op.label);
    }
  }
  std::fclose(f);
}

Trace Trace::load(const std::string& path) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) throw std::runtime_error("cannot read " + path);
  char magic[8];
  if (std::fread(magic, 1, 8, f) != 8 || std::memcmp(magic, kMagic, 8) != 0)
    throw std::runtime_error("not a Backstitch trace: " + path);
  Trace t;
  t.workload = static_cast<Workload>(r32(f));
  if (std::fread(&t.seed, 8, 1, f) != 1) throw std::runtime_error("trace: short read");
  t.base_n = r32(f);
  t.dim = r32(f);
  t.initial.resize(r32(f));
  if (std::fread(t.initial.data(), 4, t.initial.size(), f) != t.initial.size())
    throw std::runtime_error("trace: short read");
  t.label_src.resize(r32(f));
  if (std::fread(t.label_src.data(), 4, t.label_src.size(), f) != t.label_src.size())
    throw std::runtime_error("trace: short read");
  t.extra.dim = t.dim;
  t.extra.n = r32(f);
  t.extra.data.resize(static_cast<size_t>(t.extra.n) * t.dim);
  if (std::fread(t.extra.data.data(), 4, t.extra.data.size(), f) != t.extra.data.size())
    throw std::runtime_error("trace: short read");
  t.rounds.resize(r32(f));
  for (auto& r : t.rounds) {
    r.resize(r32(f));
    for (auto& op : r) {
      op.type = static_cast<OpType>(r32(f));
      op.label = r32(f);
    }
  }
  std::fclose(f);
  return t;
}

}  // namespace bgr

namespace bgr {

Matrix<int32_t> trace_ground_truth(const Matrix<float>& base, const Trace& t, const Matrix<float>& queries, uint32_t k,
                                   uint32_t threads, uint32_t M) {
  const Matrix<float> all = combined_vectors(base, t);
  const uint32_t dim = all.dim, nq = queries.n, R = static_cast<uint32_t>(t.rounds.size());
  M = std::max(M, k);
  if (threads == 0) threads = 1;
  Matrix<int32_t> out;
  out.n = (R + 1) * nq;
  out.dim = k;
  out.data.assign(static_cast<size_t>(out.n) * k, -1);

  // Live labels, maintained round by round (shared, read-only inside a round).
  std::vector<uint8_t> live(t.num_labels(), 0);
  for (uint32_t l : t.initial) live[l] = 1;
  using Item = std::pair<float, uint32_t>;  // (distance, label); ties by row via label order below
  std::vector<std::vector<Item>> top(nq);
  auto less = [&](const Item& a, const Item& b) {
    return a.first < b.first || (a.first == b.first && t.label_src[a.second] < t.label_src[b.second]);
  };
  std::vector<uint32_t> live_list;
  auto recompute = [&](uint32_t q) {
    std::vector<Item>& v = top[q];
    v.clear();
    for (uint32_t l : live_list) {
      const Item it{l2sq(queries.row(q), all.row(t.label_src[l]), dim), l};
      if (v.size() == M && !less(it, v.back())) continue;
      v.insert(std::upper_bound(v.begin(), v.end(), it, less), it);
      if (v.size() > M) v.pop_back();
    }
  };
  auto parallel = [&](auto&& fn) {
    std::atomic<uint32_t> next{0};
    std::vector<std::thread> pool;
    for (uint32_t th = 0; th < threads; ++th)
      pool.emplace_back([&] {
        for (uint32_t q; (q = next.fetch_add(1)) < nq;) fn(q);
      });
    for (auto& th : pool) th.join();
  };
  auto emit = [&](uint32_t r) {
    for (uint32_t q = 0; q < nq; ++q)
      for (uint32_t j = 0; j < k && j < top[q].size(); ++j)
        out.row(r * nq + q)[j] = static_cast<int32_t>(top[q][j].second);
  };
  for (uint32_t l = 0; l < live.size(); ++l)
    if (live[l]) live_list.push_back(l);
  parallel(recompute);
  emit(0);
  for (uint32_t r = 0; r < R; ++r) {
    std::vector<uint32_t> ins;
    for (const auto& op : t.rounds[r]) {
      live[op.label] = op.type == OpType::Insert ? 1 : 0;
      if (op.type == OpType::Insert) ins.push_back(op.label);
    }
    // A label inserted and deleted in the same round is not live at the end.
    ins.erase(std::remove_if(ins.begin(), ins.end(), [&](uint32_t l) { return !live[l]; }), ins.end());
    live_list.clear();
    for (uint32_t l = 0; l < live.size(); ++l)
      if (live[l]) live_list.push_back(l);
    parallel([&](uint32_t q) {
      std::vector<Item>& v = top[q];
      v.erase(std::remove_if(v.begin(), v.end(), [&](const Item& it) { return !live[it.second]; }), v.end());
      if (v.size() < k) {
        recompute(q);
        return;
      }
      // v is the exact top-|v|; an insert belongs only if it beats the last.
      for (uint32_t l : ins) {
        const Item it{l2sq(queries.row(q), all.row(t.label_src[l]), dim), l};
        if (!less(it, v.back())) continue;
        v.insert(std::upper_bound(v.begin(), v.end(), it, less), it);
        v.pop_back();
      }
    });
    emit(r + 1);
  }
  return out;
}

}  // namespace bgr
