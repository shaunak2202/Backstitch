#include "bgr/bench/runner.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>

#include "bgr/groundtruth.h"
#include "bgr/meta.h"

namespace bgr {

namespace fs = std::filesystem;

namespace {

// FNV-1a: stable across platforms and standard libraries, unlike std::hash.
std::string fnv_hex(const std::string& s) {
  uint64_t h = 1469598103934665603ULL;
  for (unsigned char ch : s) {
    h ^= ch;
    h *= 1099511628211ULL;
  }
  char buf[17];
  std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(h));
  return buf;
}

std::string trace_key(const RunConfig& c) {
  const auto& t = c.trace;
  return fnv_hex(fs::absolute(c.base).string() + "|" + std::to_string(c.max_base) + "|" + to_string(t.workload) + "|" +
                 std::to_string(t.seed) + "|" + std::to_string(t.rounds) + "|" + std::to_string(t.init_frac) + "|" +
                 std::to_string(t.update_frac) + "|" + std::to_string(t.rho) + "|" + std::to_string(t.clusters) + "|" +
                 std::to_string(t.window_frac));
}

std::string data_dir() {
  return source_dir() + "/data";
}

// Waits until `t` (steady ns): sleep until 200 us before, then spin. Plain
// sleeps on macOS overshoot by a few hundred microseconds; the search loop
// below keeps that timer slack out of response time (ADR-014). Spinning for
// longer was tried and made things worse on a mixed P/E-core laptop: more
// threads at 100% than performance cores pushes searches onto E-cores.
void wait_until(uint64_t t) {
  for (;;) {
    const uint64_t now = now_ns();
    if (now >= t) return;
    if (t - now > 300000)
      std::this_thread::sleep_for(std::chrono::nanoseconds(t - now - 200000));
    else
      cpu_relax();
  }
}

struct SearchRec {
  uint64_t t_sched;   // scheduled start, ns since run start
  uint64_t response;  // completion - reference start (ADR-014): the scheduled start if
                      // the thread was still busy at that time, else the actual start
  uint64_t service;   // completion - actual start
  uint32_t round;
  uint16_t thread;
  uint16_t tomb;  // tombstoned nodes expanded ("hidden but not bypassed")
};
static_assert(sizeof(SearchRec) == 32);

struct UpdateRec {
  uint64_t t_sched;
  uint64_t service;  // duration of the call
  uint64_t lag;      // actual start - scheduled start
  uint32_t round;
  uint32_t type;  // 0 insert, 1 delete
};
static_assert(sizeof(UpdateRec) == 32);

double pct_us(std::vector<uint64_t>& v, double p) {
  if (v.empty()) return 0;
  std::sort(v.begin(), v.end());
  const size_t i = std::min(v.size() - 1, static_cast<size_t>(p / 100.0 * static_cast<double>(v.size())));
  return static_cast<double>(v[i]) / 1e3;
}

template <class T>
void write_bin(const std::string& path, const std::vector<T>& v) {
  std::ofstream f(path, std::ios::binary);
  f.write(reinterpret_cast<const char*>(v.data()), static_cast<std::streamsize>(v.size() * sizeof(T)));
}

}  // namespace

std::string trace_cache_path(const RunConfig& c) {
  return data_dir() + "/traces/" + trace_key(c) + ".trace";
}

std::string gt_cache_path(const RunConfig& c) {
  return data_dir() + "/traces/" + trace_key(c) + "_gt_q" + std::to_string(c.recall_queries) + "_k" +
         std::to_string(c.k) + ".ibin";
}

std::string index_cache_path(const RunConfig& c) {
  const auto& x = c.index;
  return data_dir() + "/indexes/" +
         fnv_hex(trace_key(c) + "|" + std::to_string(x.R) + "|" + std::to_string(x.R_relaxed) + "|" +
                 std::to_string(x.L_build) + "|" + std::to_string(x.alpha) + "|" + std::to_string(x.build_passes) +
                 "|" + std::to_string(c.seed)) +
         ".idx";
}

RunResult run_experiment(const RunConfig& c) {
  RunResult res;
  const MachineInfo mi = machine_info();
  const bool bg = c.engine.version == Version::Background;
  const uint32_t fg_threads = c.search_threads + 1 + (bg ? c.engine.workers : 0);
  if (fg_threads > mi.physical_cores && !c.allow_oversubscribe) {
    res.error = "threads (" + std::to_string(fg_threads) + ") exceed physical cores (" +
                std::to_string(mi.physical_cores) + "); set load.allow_oversubscribe to override";
    return res;
  }
  const uint32_t build_threads = c.build_threads ? c.build_threads : mi.physical_cores;

  // ---- inputs (untimed) --------------------------------------------------------------
  const Matrix<float> base = read_vectors(c.base, c.max_base);
  Matrix<float> queries = read_vectors(c.queries);
  Matrix<float> probe_q = queries;
  probe_q.n = std::min(c.recall_queries, queries.n);
  probe_q.data.resize(static_cast<size_t>(probe_q.n) * probe_q.dim);

  fs::create_directories(data_dir() + "/traces");
  fs::create_directories(data_dir() + "/indexes");
  Trace trace;
  if (fs::exists(trace_cache_path(c))) {
    trace = Trace::load(trace_cache_path(c));
  } else {
    std::printf("[run] generating %s trace\n", to_string(c.trace.workload).c_str());
    trace = generate_trace(base, c.trace);
    trace.save(trace_cache_path(c));
  }
  Matrix<int32_t> gt;
  double gt_seconds = 0;
  if (fs::exists(gt_cache_path(c))) {
    gt = read_ibin(gt_cache_path(c));
  } else {
    std::printf("[run] computing per-round ground truth (%u queries, %zu rounds)\n", probe_q.n, trace.rounds.size());
    const uint64_t t0 = now_ns();
    gt = trace_ground_truth(base, trace, probe_q, c.k, build_threads);
    gt_seconds = static_cast<double>(now_ns() - t0) / 1e9;
    write_ibin(gt_cache_path(c), gt);
  }
  const Matrix<float> vecs = combined_vectors(base, trace);

  IndexParams ip = c.index;
  ip.dim = base.dim;
  ip.capacity = static_cast<uint32_t>(trace.initial.size() + trace.total_inserts() + 1);
  std::unique_ptr<Index> idx;
  double build_seconds = 0;
  bool index_cached = false;
  if (fs::exists(index_cache_path(c))) {
    idx = Index::load(index_cache_path(c), ip.capacity);
    idx->reserve_labels(trace.num_labels());
    index_cached = true;
  } else {
    std::printf("[run] building initial index over %zu points\n", trace.initial.size());
    idx = std::make_unique<Index>(ip);
    idx->reserve_labels(trace.num_labels());
    std::vector<float> data(trace.initial.size() * base.dim);
    for (size_t i = 0; i < trace.initial.size(); ++i)
      std::copy(trace.vector_of(base, trace.initial[i]), trace.vector_of(base, trace.initial[i]) + base.dim,
                data.begin() + static_cast<std::ptrdiff_t>(i * base.dim));
    const uint64_t t0 = now_ns();
    idx->build(data.data(), trace.initial.data(), static_cast<uint32_t>(trace.initial.size()), build_threads, c.seed);
    build_seconds = static_cast<double>(now_ns() - t0) / 1e9;
    idx->save(index_cache_path(c));
  }

  // Fractions of the initial size resolve to absolute limits here.
  RunConfig rc = c;
  if (c.backlog_frac > 0)
    rc.engine.backlog_limit =
        std::max<uint32_t>(1, static_cast<uint32_t>(c.backlog_frac * static_cast<double>(trace.initial.size())));
  if (c.defer_frac > 0)
    rc.engine.defer_limit =
        std::max<uint32_t>(1, static_cast<uint32_t>(c.defer_frac * static_cast<double>(trace.initial.size())));

  // ---- output directory and metadata ---------------------------------------------------
  res.dir = make_run_dir(c.results_root.empty() ? source_dir() + "/results" : c.results_root, c.name);
  write_json(res.dir + "/config.json", to_json(rc));
  nlohmann::json meta = run_meta(c.seed);
  meta["threads"] = {{"search", c.search_threads},
                     {"update", 1},
                     {"workers", bg ? c.engine.workers : 0},
                     {"total_timed", fg_threads},
                     {"build", build_threads},
                     {"oversubscribed", fg_threads > mi.physical_cores}};
  meta["trace_file"] = trace_cache_path(c);
  meta["index_cache"] = index_cache_path(c);
  meta["index_cached"] = index_cached;
  meta["build_seconds"] = build_seconds;
  meta["ground_truth_seconds"] = gt_seconds;
  write_json(res.dir + "/meta.json", meta);
  if (!meta["busy_processes"].get<std::string>().empty())
    std::printf("[run] WARNING: other processes are using CPU before the timed phase; latencies may be skewed:\n%s\n",
                meta["busy_processes"].get<std::string>().c_str());

  // ---- timed phase ---------------------------------------------------------------------
  Engine engine(*idx, rc.engine);
  std::atomic<Index*> current{idx.get()};
  std::unique_ptr<Index> rebuilt;  // owns the index after a rebuild
  std::atomic<uint32_t> round_now{0};
  std::atomic<bool> stop{false}, pause{false};
  std::atomic<uint32_t> paused{0};
  const uint64_t t0 = now_ns();

  std::vector<std::vector<SearchRec>> srecs(c.search_threads);
  std::vector<std::thread> searchers;
  for (uint32_t t = 0; t < c.search_threads; ++t) {
    srecs[t].reserve(1 << 20);
    searchers.emplace_back([&, t] {
      SearchScratch s(ip.capacity);
      std::vector<uint32_t> out;
      const uint64_t interval = c.fixed_rate ? static_cast<uint64_t>(1e9 / c.search_qps_per_thread) : 0;
      uint64_t next = t0 + interval * t / std::max(1u, c.search_threads);
      uint64_t count = 0, prev_end = 0;
      while (!stop.load(std::memory_order_relaxed)) {
        if (pause.load(std::memory_order_acquire)) {  // rebuild: searches paused
          paused.fetch_add(1);
          while (pause.load(std::memory_order_acquire)) std::this_thread::sleep_for(std::chrono::microseconds(100));
          paused.fetch_sub(1);
          next = now_ns();  // the paused interval is reported separately, not as latency
          continue;
        }
        // Busy past the slot = real queueing, counted from the schedule
        // (coordinated omission). Idle and woken late = timer slack, counted
        // from the actual start; the lateness is still recorded (t_sched).
        const bool behind = c.fixed_rate && prev_end > next;
        if (c.fixed_rate) wait_until(next);
        const uint64_t start = now_ns();
        const uint64_t sched = c.fixed_rate ? next : start;
        const uint64_t ref = behind ? sched : start;
        const uint32_t q = static_cast<uint32_t>((count * c.search_threads + t) % queries.n);
        SearchStats st;
        current.load(std::memory_order_acquire)->search(queries.row(q), c.k, c.L_search, s, out, &st);
        const uint64_t end = now_ns();
        prev_end = end;
        srecs[t].push_back({sched - t0, end - ref, end - start, round_now.load(std::memory_order_relaxed),
                            static_cast<uint16_t>(t),
                            static_cast<uint16_t>(std::min<uint32_t>(st.tombstoned_expanded, 65535))});
        ++count;
        if (c.fixed_rate) next += interval;
      }
    });
  }

  std::vector<UpdateRec> urecs;
  urecs.reserve(trace.total_inserts() * 2 + 16);
  std::ofstream rounds_csv(res.dir + "/rounds.csv");
  rounds_csv << "round,t_start_s,t_end_s,ops,deletes,inserts,backlog,queued,parked,repairs_done,live,deleted,"
                "repaired,detached,recall,unreachable_live,isolated,antihubs,superhubs,mean_live_in_degree,"
                "probe_seconds,rebuild_seconds\n";
  std::ofstream indeg_csv(res.dir + "/raw/indegree.csv");
  const uint32_t R = ip.R, tau_low = R / 8, tau_high = 4 * R;  // CONDA §3.2.2
  SearchScratch probe_s(ip.capacity);
  std::vector<uint32_t> probe_out;
  double recall_sum = 0, recall_min = 1;

  auto snapshot = [&](uint32_t r, double ts, uint32_t ops, uint32_t dels, uint32_t ins, double rebuild_s) {
    const uint64_t p0 = now_ns();
    Index& ix = *current.load();
    double rs = 0;
    for (uint32_t q = 0; q < probe_q.n; ++q) {
      ix.search(probe_q.row(q), c.k, c.L_search, probe_s, probe_out);
      rs += recall_at_k(probe_out, gt.row(r * probe_q.n + q), c.k);
    }
    const double recall = rs / probe_q.n;
    recall_sum += recall;
    recall_min = std::min(recall_min, recall);
    const uint64_t unreachable = ix.count_unreachable_live();
    const auto hist = ix.live_in_degree_histogram();
    uint64_t live = 0, anti = 0, super = 0, iso = 0;
    double sum = 0;
    for (size_t d = 0; d < hist.size(); ++d) {
      live += hist[d];
      sum += static_cast<double>(d) * static_cast<double>(hist[d]);
      if (d == 0) iso += hist[d];
      if (d <= tau_low) anti += hist[d];
      if (d >= tau_high) super += hist[d];
    }
    indeg_csv << r;
    for (uint64_t h : hist) indeg_csv << "," << h;
    indeg_csv << "\n";
    const double probe_s_sec = static_cast<double>(now_ns() - p0) / 1e9;
    rounds_csv << r << "," << ts << "," << static_cast<double>(now_ns() - t0) / 1e9 << "," << ops << "," << dels << ","
               << ins << "," << engine.backlog() << "," << engine.queued() << "," << engine.parked() << ","
               << engine.repairs_done() << "," << live << "," << ix.count_state(NodeState::Deleted) << ","
               << ix.count_state(NodeState::Repaired) << "," << ix.count_state(NodeState::Detached) << "," << recall
               << "," << unreachable << "," << iso << "," << anti << "," << super << ","
               << (live ? sum / static_cast<double>(live) : 0) << "," << probe_s_sec << "," << rebuild_s << "\n";
    rounds_csv.flush();
    std::printf("[round %3u] recall %.4f backlog %6llu unreachable %4llu antihubs %6llu\n", r, recall,
                static_cast<unsigned long long>(engine.backlog()), static_cast<unsigned long long>(unreachable),
                static_cast<unsigned long long>(anti));
    std::fflush(stdout);
  };

  snapshot(0, 0.0, 0, 0, 0, 0.0);
  SearchScratch us(ip.capacity);
  PruneScratch ups;
  std::vector<double> rebuild_times;
  for (uint32_t r = 1; r <= trace.rounds.size(); ++r) {
    round_now.store(r);
    const auto& ops = trace.rounds[r - 1];
    const uint64_t rs = now_ns();
    uint32_t dels = 0, ins = 0;
    for (size_t i = 0; i < ops.size(); ++i) {
      const uint64_t sched = c.update_ops_per_sec > 0
                                 ? rs + static_cast<uint64_t>(static_cast<double>(i) * 1e9 / c.update_ops_per_sec)
                                 : now_ns();
      if (c.update_ops_per_sec > 0) wait_until(sched);
      const uint64_t a = now_ns();
      if (ops[i].type == OpType::Delete) {
        engine.remove(ops[i].label, r);
        ++dels;
      } else {
        engine.insert(ops[i].label, vecs.row(trace.label_src[ops[i].label]), us, ups);
        ++ins;
      }
      const uint64_t b = now_ns();
      urecs.push_back({sched - t0, b - a, a - sched, r, ops[i].type == OpType::Delete ? 1u : 0u});
    }
    if (c.settle_seconds > 0) std::this_thread::sleep_for(std::chrono::duration<double>(c.settle_seconds));
    double rebuild_s = 0;
    if (c.engine.version == Version::Rebuild && c.rebuild_every && r % c.rebuild_every == 0) {
      pause.store(true, std::memory_order_release);
      while (paused.load() < c.search_threads) std::this_thread::sleep_for(std::chrono::microseconds(50));
      const uint64_t b0 = now_ns();
      auto fresh = rebuild_from_live(*current.load(), build_threads, c.seed + r);
      engine.replace_index(*fresh);
      current.store(fresh.get(), std::memory_order_release);
      rebuilt = std::move(fresh);  // frees the previous rebuilt index (searchers are paused)
      rebuild_s = static_cast<double>(now_ns() - b0) / 1e9;
      rebuild_times.push_back(rebuild_s);
      pause.store(false, std::memory_order_release);
    }
    snapshot(r, static_cast<double>(rs - t0) / 1e9, static_cast<uint32_t>(ops.size()), dels, ins, rebuild_s);
  }
  stop.store(true);
  for (auto& th : searchers) th.join();
  const double run_seconds = static_cast<double>(now_ns() - t0) / 1e9;
  const uint64_t backlog_at_end = engine.backlog();
  const uint64_t d0 = now_ns();
  engine.flush_parked(static_cast<uint32_t>(trace.rounds.size()));
  engine.wait_idle();
  const double drain_seconds = static_cast<double>(now_ns() - d0) / 1e9;
  engine.stop(true);

  // ---- raw records and summary -----------------------------------------------------------
  std::vector<SearchRec> all_s;
  for (auto& v : srecs) all_s.insert(all_s.end(), v.begin(), v.end());
  std::sort(all_s.begin(), all_s.end(), [](const SearchRec& a, const SearchRec& b) { return a.t_sched < b.t_sched; });
  write_bin(res.dir + "/raw/search.bin", all_s);
  write_bin(res.dir + "/raw/updates.bin", urecs);
  {
    std::ofstream f(res.dir + "/raw/FORMAT.md");
    f << "# Raw record formats (little-endian)\n\n"
         "search.bin: 32-byte records {u64 t_sched_ns, u64 response_ns, u64 service_ns, u32 round, u16 thread, "
         "u16 tombstoned_expanded}. t_sched_ns is the scheduled start relative to the start of the timed phase. "
         "service = completion - actual start. response = completion - scheduled start when the thread was still "
         "busy with the previous search at the scheduled time (queueing counts), else completion - actual start "
         "(OS timer slack does not count); see docs/decisions.md ADR-014.\n\n"
         "updates.bin: 32-byte records {u64 t_sched_ns, u64 service_ns, u64 lag_ns, u32 round, u32 type} with type 0 "
         "= insert, 1 = delete. lag = actual start - scheduled start.\n\n"
         "repairs.csv: one row per repair job; times in ns relative to the start of the timed phase.\n\n"
         "indegree.csv: round, then the count of live nodes with live in-degree 0, 1, ..., 8R (last bucket = 8R "
         "or more).\n";
  }
  const auto recs = engine.take_records();
  {
    std::ofstream f(res.dir + "/raw/repairs.csv");
    f << "node,round,enqueue_ns,dequeue_ns,start_ns,duration_ns,fix,risk,in_found,salc_light,salc_heavy,retries,"
         "prunes,edges_added,outs_repaired,outs_skipped,thread\n";
    for (const auto& r : recs)
      f << r.job.node << "," << r.job.round << "," << r.job.enqueue_ns - t0 << "," << r.dequeue_ns - t0 << ","
        << r.out.start_ns - t0 << "," << r.out.duration_ns << "," << to_string(r.out.fix) << "," << r.out.risk << ","
        << r.out.in_found << "," << r.out.salc_light << "," << r.out.salc_heavy << "," << r.out.retries << ","
        << r.out.prunes << "," << r.out.edges_added << "," << r.out.outs_repaired << "," << r.out.outs_skipped << ","
        << r.thread << "\n";
  }
  std::vector<uint64_t> resp, serv, late, del_lat, ins_lat, upd_lag;
  for (const auto& s : all_s) {
    resp.push_back(s.response);
    serv.push_back(s.service);
    late.push_back(s.response - s.service);  // queueing behind the schedule (0 when the thread was idle)
  }
  for (const auto& u : urecs) upd_lag.push_back(u.lag);
  for (const auto& u : urecs) (u.type ? del_lat : ins_lat).push_back(u.service);
  uint64_t cheap = 0, careful = 0;
  std::vector<uint64_t> rep_dur;
  for (const auto& r : recs) {
    cheap += r.out.fix == Fix::Cheap;
    careful += r.out.fix == Fix::Careful;
    rep_dur.push_back(r.out.duration_ns);
  }
  const auto inv = current.load()->check_invariants(true);
  nlohmann::json summary = {
      {"searches", all_s.size()},
      {"search_response_us",
       {{"p50", pct_us(resp, 50)},
        {"p99", pct_us(resp, 99)},
        {"p999", pct_us(resp, 99.9)},
        {"max", pct_us(resp, 100)}}},
      {"search_service_us",
       {{"p50", pct_us(serv, 50)},
        {"p99", pct_us(serv, 99)},
        {"p999", pct_us(serv, 99.9)},
        {"max", pct_us(serv, 100)}}},
      {"search_queueing_us", {{"p50", pct_us(late, 50)}, {"p99", pct_us(late, 99)}, {"p999", pct_us(late, 99.9)}}},
      {"update_lag_us", {{"p50", pct_us(upd_lag, 50)}, {"p99", pct_us(upd_lag, 99)}, {"max", pct_us(upd_lag, 100)}}},
      {"delete_us",
       {{"p50", pct_us(del_lat, 50)},
        {"p99", pct_us(del_lat, 99)},
        {"p999", pct_us(del_lat, 99.9)},
        {"max", pct_us(del_lat, 100)}}},
      {"insert_us", {{"p50", pct_us(ins_lat, 50)}, {"p99", pct_us(ins_lat, 99)}, {"max", pct_us(ins_lat, 100)}}},
      {"repair_us", {{"p50", pct_us(rep_dur, 50)}, {"p99", pct_us(rep_dur, 99)}, {"max", pct_us(rep_dur, 100)}}},
      {"recall_mean", recall_sum / static_cast<double>(trace.rounds.size() + 1)},
      {"recall_min", recall_min},
      {"repairs", recs.size()},
      {"repairs_cheap", cheap},
      {"repairs_careful", careful},
      {"backlog_at_end", backlog_at_end},
      {"drain_seconds", drain_seconds},
      {"run_seconds", run_seconds},
      {"rebuild_seconds", rebuild_times},
      {"invariants_ok", inv.ok},
      {"invariant_error", inv.first_error},
  };
  write_json(res.dir + "/summary.json", summary);
  std::printf("[run] done: %s\n  search p99.9 response %.1f us, recall mean %.4f, delete p99 %.1f us, invariants %s\n",
              res.dir.c_str(), summary["search_response_us"]["p999"].get<double>(),
              summary["recall_mean"].get<double>(), summary["delete_us"]["p99"].get<double>(),
              inv.ok ? "ok" : inv.first_error.c_str());
  res.ok = inv.ok;
  if (!inv.ok) res.error = inv.first_error;
  return res;
}

}  // namespace bgr
