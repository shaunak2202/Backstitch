#pragma once
// Minimal --key value / --flag parser for the command-line tools.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace bgr {

class Args {
 public:
  Args(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
      std::string k = argv[i];
      if (k.rfind("--", 0) != 0) {
        std::fprintf(stderr, "unexpected argument %s\n", argv[i]);
        std::exit(2);
      }
      k = k.substr(2);
      if (i + 1 < argc && std::string(argv[i + 1]).rfind("--", 0) != 0)
        kv_[k] = argv[++i];
      else
        kv_[k] = "1";
    }
  }
  bool has(const std::string& k) const { return kv_.count(k) > 0; }
  std::string str(const std::string& k, const std::string& def = "") const {
    auto it = kv_.find(k);
    return it == kv_.end() ? def : it->second;
  }
  std::string req(const std::string& k) const {
    if (!has(k)) {
      std::fprintf(stderr, "missing required --%s\n", k.c_str());
      std::exit(2);
    }
    return str(k);
  }
  uint64_t u64(const std::string& k, uint64_t def) const { return has(k) ? std::stoull(str(k)) : def; }
  uint32_t u32(const std::string& k, uint32_t def) const { return static_cast<uint32_t>(u64(k, def)); }
  float f32(const std::string& k, float def) const { return has(k) ? std::stof(str(k)) : def; }
  std::vector<uint32_t> u32_list(const std::string& k, const std::vector<uint32_t>& def) const {
    if (!has(k)) return def;
    std::vector<uint32_t> out;
    std::stringstream ss(str(k));
    std::string tok;
    while (std::getline(ss, tok, ',')) out.push_back(static_cast<uint32_t>(std::stoul(tok)));
    return out;
  }
  const std::map<std::string, std::string>& all() const { return kv_; }

 private:
  std::map<std::string, std::string> kv_;
};

}  // namespace bgr
