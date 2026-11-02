// Runs one experiment from a JSON config (configs/*.json).
//
//   bgr_run --config configs/rq1_background.json
//           [--override '{"engine": {"workers": 4}}'] [--name other_name]
//
// --override is a JSON merge patch (RFC 7386) applied to the config, used by
// sweeps such as RQ4's worker counts. Exit status 0 only if the run finished
// and the final graph passed the invariant check.
#include <cstdio>
#include <fstream>

#include "args.h"
#include "bgr/bench/runner.h"

using namespace bgr;

int main(int argc, char** argv) {
  Args a(argc, argv);
  std::ifstream f(a.req("config"));
  if (!f) {
    std::fprintf(stderr, "cannot read %s\n", a.str("config").c_str());
    return 2;
  }
  nlohmann::json j = nlohmann::json::parse(f, nullptr, true, true);
  if (a.has("override")) j.merge_patch(nlohmann::json::parse(a.str("override")));
  if (a.has("name")) j["name"] = a.str("name");
  RunConfig c;
  try {
    c = parse_run_config(j);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "bad config: %s\n", e.what());
    return 2;
  }
  const RunResult r = run_experiment(c);
  if (!r.ok) {
    std::fprintf(stderr, "run failed: %s\n", r.error.c_str());
    return 1;
  }
  return 0;
}
