# CLAUDE.md

## Project

**Backstitch: Background Repair for Graph Vector Indexes.** Course research project for CS 594 Vector Databases, UIC, Fall 2026 (Prof. Abolfazl Asudeh). Two-person team.

We are building an in-memory graph vector index where a delete only marks the node and returns, and all repair runs in background workers. The headline result is one chart: P99.9 search latency over time, with recall beside it, for inline repair versus background repair on the same index and workload. The claim to test is that the background version stays flat with no loss in recall.

Where things live:

- `docs/project_plan.md`: the plan we presented (research questions, versions, workloads, metrics)
- `docs/papers/`: the papers (PDFs, not committed)
- `docs/algorithms.md`: paper-accurate pseudocode with algorithm and section numbers
- `docs/design.md`: data layout, locking, job format, trigger and router semantics
- `docs/decisions.md`: short ADR-style decision log
- `STATUS.md`: done, next, open questions, deviations from the plan

## Where each idea comes from

| Paper | Role | What we take |
|---|---|---|
| SPFresh (SOSP 2023) | Architecture | The foreground does the cheapest step and returns; background workers repair from a job queue |
| CONDA (PVLDB 2026) | Trigger, locate, lazy delete | Repair when a node's connectivity is at risk. Find a deleted node's in-neighbors with a local greedy search instead of an O(\|V\|) scan (Algorithm 4; defaults L_d=128, k_d=50, c=3) |
| Greator (PVLDB 2026) | Cheap fix | SALC (Algorithm 2): if fewer than T=2 of a node's out-neighbors were deleted, fill the free slots with the deleted neighbor's closest survivors and skip pruning; otherwise heavy repair. Relaxed neighbor limit R′=R+1 when adding reverse edges |
| Wolverine (PVLDB 2025) | Careful fix | Add up to δ_in new in-edges into each out-neighbor of the deleted node, from well-placed candidates (Wolverine++, §4; default δ_in=32) |
| FreshDiskANN (arXiv 2105.09613) | Base index | Vamana insert, RobustPrune with α, delete consolidation (also Greator's heavy fallback) |

Paper defaults are starting points. Make every parameter a config value. Our own starting values for the base graph: R=64, L_build=100, α=1.2 (tune on SIFT1M and record the result).

## Versions compared

| Version | Foreground delete | Repair |
|---|---|---|
| `lazy_only` | Mark deleted | None (lower bound) |
| `inline` | Mark deleted, repair before returning | Wolverine-style, immediate |
| `background` | Mark deleted, return | Queued; cheap or careful fix chosen by trigger and router |
| `rebuild` | Mark deleted | Full rebuild every N rounds (recall upper bound) |

For the main comparison (RQ1), `inline` and `background` use the same router policy, so the only difference is where repair runs. Routing is its own experiment (RQ5). `rebuild` runs at round boundaries with searches paused; report its rebuild time separately, since it is a recall reference, not a latency competitor.

## Rules

1. No hand-written numbers. Anything in README or docs comes from a saved run in `results/`; otherwise write TBD.
2. Every run saves its config, seed, git commit, build flags, machine info and raw per-operation latencies.
3. Inline and background call the same repair functions. Inserts are identical in every version.
4. Searches never write to the graph. A deleted node is excluded from results immediately but is still traversed for routing until repair bypasses it (the plan's "hidden but not yet bypassed"). Inserts never pick a deleted node as a neighbor.
5. Recall is 10-recall@10 against brute force over the live set at that moment. The live set changes every round, so the ground truth does too.
6. No Python in the timed path. Searches, updates, workers and load generation are C++ threads.
7. Do not reuse a deleted node's slot in v1. Revisit only once in-degree tracking proves nothing points to it.
8. Implement from paper pseudocode, cite algorithm and section numbers in code comments, and log every deviation in `docs/decisions.md`.
9. Ask before changing the plan's versions, workloads, metrics or research questions, before any download over 2 GB, and before anything irreversible. Never add a git remote or push.

## Known deviations from the papers (keep this list current)

- CONDA marks a delete with a sentinel inside the vector and lets searches drop stale edges as they find them (§4.5.2). We keep a separate tombstone flag, because background repair still needs the deleted vector, and we keep searches read-only (the plan's concurrency rule). Stale edges are cleaned by repair jobs instead.
- CONDA reuses freed slots right away (§4.5.2). We do not, in v1 (rule 7).
- Greator's topology file, page layout and SSD I/O are out of scope (this project is in-memory). We take SALC and the relaxed limit only.
- SPFresh's storage engine is out of scope. We take the foreground and background split only.

## Stack

- C++20, CMake, `std::thread`. GoogleTest and nlohmann/json via FetchContent. No OpenMP (Apple clang does not ship it).
- Python 3 in a venv with `requirements.txt`, only for downloads, workload traces, checks and plots.
- Per-node locks: a compact reader-writer spinlock (a few bytes per node), not `std::shared_mutex` per node, which is very large on macOS. When locking several nodes, lock in ascending id order. CONDA §4.5.3 uses the same shared-for-search, exclusive-for-update scheme.
- Build options for sanitizers: `-DBGR_TSAN=ON`, `-DBGR_ASAN=ON`.

## Hardware

The development machine is an Apple Silicon MacBook Air. It is fanless (it throttles on long runs), mixes performance and efficiency cores, and does not allow thread pinning, so tail latencies measured on it are noisy. Use it for development and smoke runs. Final latency runs go on a Linux machine, so keep the build portable (no x86-only intrinsics without a fallback) and record the machine with every result. Keep total threads at or below the physical core count.

## Team split (from the plan)

- **Part A (Shaunak):** graph index core, lazy delete, CONDA trigger, Greator cheap fix.
- **Part B (teammate):** background pipeline, job queue and workers, Wolverine careful fix, benchmark harness.

The halves meet at one interface: the pipeline calls `repair(job)` and the router decides which fix runs. Keep the module boundary clean so each person can own their half.

## Commands

- `make build`: Release build into `build/` (warnings as errors)
- `make test`: ctest (unit tests + 10 s stress test)
- `make tsan` / `make asan`: sanitizer builds + stress tests. On this Mac they use Homebrew LLVM, because Apple clang 17's sanitizer runtimes crash or hang on macOS 26 (ADR-013)
- `make data` (SIFT10K, SIFT1M) / `make data-deep` (DEEP1M, ~384 MB range download)
- `make static`: Phase 1 static SIFT1M sweep → `results/static_sift1m/`
- `make delete-check`: Phase 2 10%-delete check on SIFT100K → `results/delete10_sift100k/`
- `make smoke`: every experiment at the SIFT100K smoke profile, then plots and README tables
- `make plots` / `make readme`: regenerate plots and README tables from `results/`
- One run: `./build/bgr_run --config <json> [--override '<merge patch>']`; one experiment: `.venv/bin/python -I scripts/run_experiments.py --profile configs/profiles/<p>.json --experiment configs/experiments/<e>.json`
- Full Linux runs: `scripts/run_all.sh [sift1m|deep1m|all]`
- `make format`: clang-format
- macOS has no `timeout`; use `perl -e 'alarm shift; exec @ARGV' <secs> <cmd>`
