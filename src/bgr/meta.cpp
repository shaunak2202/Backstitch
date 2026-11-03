#include "bgr/meta.h"

#include <array>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <thread>

#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif
#include <stdlib.h>
#include <sys/utsname.h>
#include <unistd.h>

#ifndef BGR_BUILD_FLAGS
#define BGR_BUILD_FLAGS "unknown"
#endif
#ifndef BGR_SOURCE_DIR
#define BGR_SOURCE_DIR "."
#endif

namespace bgr {

namespace {

std::string run_cmd(const std::string& cmd) {
  std::string out;
  FILE* p = popen(cmd.c_str(), "r");
  if (!p) return out;
  std::array<char, 512> buf{};
  while (std::fgets(buf.data(), buf.size(), p)) out += buf.data();
  pclose(p);
  while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
  return out;
}

#if defined(__APPLE__)
template <class T>
T sysctl_num(const char* name) {
  T v{};
  size_t len = sizeof(v);
  if (sysctlbyname(name, &v, &len, nullptr, 0) != 0) return T{};
  return v;
}
std::string sysctl_str(const char* name) {
  char buf[256] = {};
  size_t len = sizeof(buf);
  if (sysctlbyname(name, buf, &len, nullptr, 0) != 0) return {};
  return buf;
}
#endif

}  // namespace

std::string source_dir() {
  return BGR_SOURCE_DIR;
}

MachineInfo machine_info() {
  MachineInfo m;
  struct utsname u{};
  if (uname(&u) == 0) m.os = std::string(u.sysname) + " " + u.release + " " + u.machine;
  m.logical_cores = std::thread::hardware_concurrency();
#if defined(__APPLE__)
  m.cpu = sysctl_str("machdep.cpu.brand_string");
  m.physical_cores =
      sysctl_num<int32_t>("hw.physicalcpu") > 0 ? static_cast<uint32_t>(sysctl_num<int32_t>("hw.physicalcpu")) : 0;
  m.perf_cores = static_cast<uint32_t>(sysctl_num<int32_t>("hw.perflevel0.physicalcpu"));
  m.efficiency_cores = static_cast<uint32_t>(sysctl_num<int32_t>("hw.perflevel1.physicalcpu"));
  m.memory_bytes = sysctl_num<uint64_t>("hw.memsize");
#else
  m.cpu = run_cmd("grep -m1 'model name' /proc/cpuinfo | cut -d: -f2- | sed 's/^ *//'");
  const std::string cores = run_cmd("lscpu -p=Core,Socket 2>/dev/null | grep -v '^#' | sort -u | wc -l");
  m.physical_cores = cores.empty() ? 0 : static_cast<uint32_t>(std::stoul(cores));
  m.perf_cores = m.physical_cores;
  const std::string mem = run_cmd("awk '/MemTotal/ {print $2}' /proc/meminfo");
  m.memory_bytes = mem.empty() ? 0 : std::stoull(mem) * 1024ULL;
#endif
  if (m.physical_cores == 0) m.physical_cores = m.logical_cores;
  return m;
}

nlohmann::json run_meta(uint64_t seed) {
  const std::string src = source_dir();
  const MachineInfo m = machine_info();
  char ts[64];
  const std::time_t t = std::time(nullptr);
  std::strftime(ts, sizeof ts, "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&t));
  nlohmann::json j;
  j["seed"] = seed;
  j["timestamp_utc"] = ts;
  j["git_commit"] = run_cmd("git -C '" + src + "' rev-parse HEAD 2>/dev/null");
  // Dirty = uncommitted changes to anything that affects a run (code, build,
  // configs, scripts); regenerated plots and docs do not count.
  j["git_dirty"] = !run_cmd("git -C '" + src +
                            "' status --porcelain --untracked-files=no -- src tools tests CMakeLists.txt configs "
                            "scripts 2>/dev/null")
                        .empty();
  j["git_dirty_any"] = !run_cmd("git -C '" + src + "' status --porcelain --untracked-files=no 2>/dev/null").empty();
  j["build_flags"] = BGR_BUILD_FLAGS;
  // Background load when the run starts: a busy machine corrupts tail
  // latencies (a stray process once did, see ADR-014), so record it.
  double load[3] = {0, 0, 0};
  if (getloadavg(load, 3) == 3) j["load_avg"] = {load[0], load[1], load[2]};
  j["top_processes"] = run_cmd("ps -Ao pid,%cpu,comm -r 2>/dev/null | head -6");
  // Any other process above 50% CPU right now (a stray spinning process shows ~100%).
  j["busy_processes"] = run_cmd("ps -Ao pid,%cpu,comm -r 2>/dev/null | awk -v me=" + std::to_string(getpid()) +
                                " 'NR>1 && $2+0 > 50 && $1 != me'");
  j["machine"] = {{"os", m.os},
                  {"cpu", m.cpu},
                  {"physical_cores", m.physical_cores},
                  {"perf_cores", m.perf_cores},
                  {"efficiency_cores", m.efficiency_cores},
                  {"logical_cores", m.logical_cores},
                  {"memory_bytes", m.memory_bytes},
                  {"hostname", run_cmd("hostname")}};
  return j;
}

std::string make_run_dir(const std::string& root, const std::string& name) {
  char ts[32];
  const std::time_t t = std::time(nullptr);
  std::strftime(ts, sizeof ts, "%Y%m%dT%H%M%SZ", std::gmtime(&t));
  std::filesystem::path p = std::filesystem::path(root) / name / ts;
  std::filesystem::create_directories(p / "raw");
  return p.string();
}

void write_json(const std::string& path, const nlohmann::json& j) {
  std::ofstream f(path);
  if (!f) throw std::runtime_error("cannot write " + path);
  f << j.dump(2) << "\n";
}

}  // namespace bgr
