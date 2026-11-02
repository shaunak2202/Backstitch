#pragma once
#include <cstdint>
#include <string>

#include <nlohmann/json.hpp>

namespace bgr {

struct MachineInfo {
  std::string os, cpu;
  uint32_t physical_cores = 0, perf_cores = 0, efficiency_cores = 0, logical_cores = 0;
  uint64_t memory_bytes = 0;
};
MachineInfo machine_info();

// Everything rule 2 asks for except the config and the raw latencies, which
// the caller writes: seed, git commit (+ dirty flag), build flags, machine.
nlohmann::json run_meta(uint64_t seed);

// Creates results/<name>/<UTC timestamp>/ and returns the path.
std::string make_run_dir(const std::string& results_root, const std::string& name);

void write_json(const std::string& path, const nlohmann::json& j);
std::string source_dir();

}  // namespace bgr
