You're building my course research project with me in this folder: **Backstitch** (Background Repair for Graph Vector Indexes), for CS 594 Vector Databases at UIC (Fall 2026). It's an in-memory graph vector index where deletes return immediately and searches stay fast, because all repair work runs in background workers. The results go into a research report, so honest measurement matters more than features.

Read these first, in order: `CLAUDE.md` (rules and decisions), `docs/project_plan.md` (the plan we presented), then the PDFs in `docs/papers/` (CONDA, Greator, Wolverine, SPFresh, FreshDiskANN). If a PDF is missing, tell me which one and continue with what's there.

## Goal

One headline comparison: P99.9 search latency over time, with recall beside it, for the same graph index with inline repair versus background repair under constant deletes. The claim to test: background stays flat with no loss in recall. Then the plan's other research questions: repair debt, trigger, number of workers, and routing.

## Environment and stack

- Development on my MacBook Air (Apple Silicon). Final tail-latency runs will happen on a Linux machine, so keep everything portable.
- C++20, CMake, `std::thread` (no OpenMP). GoogleTest and nlohmann/json via FetchContent. Sanitizer build options for TSan and ASan.
- Python 3 in a venv (`requirements.txt`) only for downloads, workload traces, ground-truth checks and plots. Nothing in the timed path.

## Hard rules (non-negotiable; full list in CLAUDE.md)

1. **No hand-written numbers.** Every number in README or docs comes from a saved run in `results/`. Otherwise it says TBD.
2. **Every run is reproducible:** config, seed, git commit, build flags, machine info and raw per-operation latencies saved with the results.
3. **Same repair code everywhere.** Inline and background call the exact same repair functions; only the thread and the timing differ. Inserts are identical in every version.
4. **Searches never write to the graph.** A deleted node is left out of results immediately but is still used for routing until repair bypasses it.
5. **Recall is 10-recall@10 against brute force over the live set at that moment**, recomputed every round.
6. **Paper-accurate algorithms.** Implement from the pseudocode, cite algorithm and section numbers in comments, and log every deviation in `docs/decisions.md`.

## Phases (finish each one before the next, run the tests, commit after each)

**Phase 0: Read and design**
Run `git init`. Write `docs/algorithms.md` with paper-accurate pseudocode for: Vamana insert and RobustPrune (FreshDiskANN); CONDA's deletion (Algorithm 4: a local greedy search from the deleted vector finds its in-neighbors, plus lazy deletion, §4.4 and §4.5); Greator's SALC (Algorithm 2, threshold T, relaxed limit R′); Wolverine, Wolverine+ and Wolverine++ (§4). Then write `docs/design.md`: data layout, per-node locking, the repair job format, the four versions, and the exact semantics of the three triggers and the router. Show me a short design summary, then keep going, unless something in the papers contradicts the plan. In that case stop and ask.

**Phase 1: Index core (Part A)**
Dataset IO (fvecs, ivecs, bvecs, fbin), L2 distance written so the compiler vectorizes it on both ARM and x86, Vamana build, greedy search, insert, lazy delete with a tombstone flag, per-node in-degree counters, save and load, and a multithreaded brute-force ground-truth tool. A script that downloads SIFT10K and SIFT1M. Check: static SIFT1M 10-recall@10 and QPS across a sweep of search list sizes, saved to `results/`.

**Phase 2: The two fixes and the router (Parts A and B)**
- **Locate:** CONDA-style local search around the deleted node to find its in-neighbors, with no O(|V|) scan. Add an exact full-scan mode, used only in tests, and report how many in-neighbors the local search misses.
- **Cheap fix:** Greator's SALC for the in-neighbors, with Greator's heavy fallback when too many of a node's neighbors are deleted.
- **Careful fix:** Wolverine++ for the deleted node's out-neighbors, adding new in-edges so they don't get stranded.
- **Router policies:** `cheap_only`, `careful_only`, `routed` (easy cases to the cheap fix, at-risk cases to the careful fix). Define "easy" and "at risk" in `docs/design.md`, starting from in-degree thresholds.
- **One interface between the halves:** the pipeline calls `repair(job)` and the router decides which fix runs.

Tests: graph invariants (out-degree bound, no self loops or duplicate edges, valid entry point), a hand-built version of Greator's Figure 7 example, reachability after deletes, and recall after deleting 10% of a SIFT1M subset (100K) under each policy, compared with lazy-only and a full rebuild.

**Phase 3: Background pipeline and concurrency (Part B)**
Job queue, worker pool, the three triggers (every delete, a node's in-degree dropping below a threshold, backlog above a limit), and the four versions from the plan behind one config switch: `lazy_only`, `inline`, `background`, `rebuild`. Compact per-node reader-writer locks acquired in id order (not `std::shared_mutex` per node, which is too big on macOS). A stress test that runs searches, inserts, deletes and repair together for several minutes on SIFT100K and then checks the invariants. It must pass under ThreadSanitizer. Start this early; don't leave concurrency to the end.

**Phase 4: Workloads and benchmark harness**
Deterministic traces from a seed:
- **Random churn:** each round deletes 1% and inserts 1%.
- **Replacement-heavy:** vectors replaced by close variants.
- **Drifting:** k-means clusters inserted in time order, oldest deleted first.

A C++ runner with S search threads (fixed rate or max rate), one update thread replaying the trace, and W background workers. Per round, record: per-operation timestamps and latencies, delete latency, backlog size, recall, unreachable live nodes (BFS from the entry point), and the in-degree histogram (antihubs at or below R/8 and superhubs at or above 4R, as in CONDA §3.2.2). Python plots, starting with the headline chart. Keep total threads at or below the physical core count, and record the count.

**Phase 5: Experiments**
JSON configs for the main question and research questions 2 to 5. Run smoke versions end to end on SIFT100K on the Mac and commit their plots. Add DEEP1M: the first 1M vectors of Deep1B plus its queries; ask me before any download over 2 GB. Write `scripts/run_all.sh` for the full SIFT1M and DEEP1M runs on a Linux machine. The text-fact set for the replacement workload and the 10M runs are stretch goals: leave them as TODOs with a plan.

## Testing and quality

- `ctest` unit tests for every algorithm, plus the stress test. Sanitizer builds via `-DBGR_TSAN=ON` and `-DBGR_ASAN=ON`.
- clang-format, and warnings as errors.
- A GitHub Actions workflow file (Linux: build, unit tests, short TSan stress test) ready for when we add a remote.
- A Makefile with one-command entry points: `make build`, `make test`, `make data`, `make smoke`, `make plots`.

## README

Structure it as: one-paragraph summary → architecture diagram (Mermaid: foreground path versus background path) → quick start from clone to a smoke-run plot → the four versions and what each one tests → results tables generated from `results/` (TBD until measured) → limitations (in-memory only, laptop latencies are noisy, a fanless Mac throttles) → future work (a disk-based pipeline with Greator's page-local writes; fused replace operations for agent memory).

## How to work with me

- After each phase, tell me in 3–5 lines what you built, how you tested it, and any trade-off you made.
- Record non-obvious decisions in `docs/decisions.md` (short ADR style), and keep `STATUS.md` current: done, next, open questions, deviations from the plan.
- Fill in the Commands section of `CLAUDE.md` once the build works.
- Don't add a git remote or push. Only stop to ask about changes to the plan (versions, workloads, metrics or research questions), downloads over 2 GB, or anything irreversible.
