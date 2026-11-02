// Brute-force ground truth: bgr_gt --base B [--max-base N] --queries Q
//   [--max-queries M] [--k 100] [--threads T] --out gt.ivecs|gt.ibin
// Optionally --check other_gt.ivecs reports agreement with a published file.
#include <cstdio>

#include "args.h"
#include "bgr/common.h"
#include "bgr/dataset_io.h"
#include "bgr/groundtruth.h"
#include "bgr/meta.h"

using namespace bgr;

int main(int argc, char** argv) {
  Args a(argc, argv);
  const auto base = read_vectors(a.req("base"), a.u32("max-base", 0));
  const auto queries = read_vectors(a.req("queries"), a.u32("max-queries", 0));
  const uint32_t k = a.u32("k", 100);
  const uint32_t threads = a.u32("threads", machine_info().physical_cores);
  const uint64_t t0 = now_ns();
  const auto gt = brute_force_knn(base, nullptr, queries, k, threads);
  std::printf("ground truth: %u queries x %u base, k=%u, %u threads, %.1f s\n", queries.n, base.n, k, threads,
              static_cast<double>(now_ns() - t0) / 1e9);
  const std::string out = a.req("out");
  if (out.size() > 5 && out.substr(out.size() - 5) == ".ibin")
    write_ibin(out, gt);
  else
    write_ivecs(out, gt);
  if (a.has("check")) {
    const auto ref = read_int_vectors(a.str("check"));
    const uint32_t kk = std::min(k, ref.dim);
    uint64_t same = 0;
    uint64_t total = 0;
    for (uint32_t q = 0; q < std::min(gt.n, ref.n); ++q) {
      std::vector<uint32_t> ours(gt.row(q), gt.row(q) + kk);
      same += static_cast<uint64_t>(recall_at_k(ours, ref.row(q), kk) * kk + 0.5);
      total += kk;
    }
    std::printf("agreement with %s at k=%u: %.6f\n", a.str("check").c_str(), kk,
                static_cast<double>(same) / static_cast<double>(total));
  }
  return 0;
}
