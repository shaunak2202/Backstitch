# Decision log

Short ADR-style entries. Newest at the bottom. Paper deviations are marked **[deviation]**.

## ADR-001 Use CONDA Algorithm 4 lines 1–3 only (locate), not its rewiring **[deviation]**
CONDA's delete (Alg. 4, §4.4) does locate (lines 1–3), in-neighbor rewiring with `c` closest replacements (4–6), in-edge supplement for out-neighbors (7–10) and CRNG pruning (11–14). The plan assigns the in-neighbor side to Greator and the out-neighbor side to Wolverine, so we take lines 1–3 and replace 4–10. Over-full nodes are pruned with RobustPrune (FreshDiskANN Alg. 3) because the base graph is Vamana, not CRNG.

## ADR-002 Tombstone flag, read-only searches, no slot reuse **[deviation]**
CONDA §4.5.2 stores the delete mark as a sentinel in the vector, drops stale edges during search, and reuses freed slots. We keep a separate state byte (repair still needs `x_d`), searches never write (rule 4), stale edges are removed by repair jobs, and slots are not reused (rule 7).

## ADR-003 The in-degree trigger is ours; CONDA has no trigger
The plan says "CONDA decides when". The full paper repairs every delete immediately (Alg. 4 runs per delete; §5.1.3) and has no deferral rule. What it does give is the in-degree analysis of §3.2: isolated nodes (in-degree 0) and antihubs (in-degree ≤ R/8) hurt recall. Our `indegree` trigger and the router's "at risk" test use that threshold. The report should say the trigger is *motivated by* CONDA's analysis, not taken from it.

## ADR-004 Inline uses the same router as background in RQ1
The plan's version table says inline is "Wolverine-style". CLAUDE.md says inline and background use the same router for RQ1 so the only difference is where repair runs. We follow CLAUDE.md for the main config and add a second RQ1 config with `careful_only` for both versions, which matches the table literally.

## ADR-005 Frozen start node
FreshDiskANN's implementation searches from a frozen point that is never deleted. We do the same: slot 0 holds a copy of the initial medoid, is never returned or deleted, and is repaired like any live node. This avoids special cases for "the entry point was deleted".

## ADR-006 4-byte reader-writer spinlock per node
`std::shared_mutex` is about 200 bytes on macOS (pthread_rwlock_t), 200 MB at 1M nodes. A 4-byte atomic with a writer bit and reader count is enough because critical sections are short (copy or rewrite one adjacency list). Writers set the writer bit and wait for readers to drain. Under heavy write contention readers could starve writers briefly; writers set the bit first, which blocks new readers.

## ADR-007 At most one node lock held at a time
SALC needs the lists of deleted neighbors while rewriting `N_out(u)`. Instead of nested locking we snapshot those lists under shared locks first, then lock `u`, re-validate, and retry if new deleted neighbors appeared. Deadlock freedom then follows trivially. A deleted node's list is immutable until DETACHED, and DETACHED requires that nothing points to it, so the snapshots stay valid.

## ADR-008 Wolverine++ on a Vamana graph, with EdgeTrim at α = 1 and overflow trim at index α **[deviation]**
Wolverine evaluates on HNSW (§5.2.1). We apply it to Vamana. Selecting new in-neighbors uses EdgeTrim (α = 1) as in §4.1. A node that overflows after receiving an in-edge is trimmed with RobustPrune at the index α, and only above R′, so the α-RNG property of the base graph is kept and Greator's relaxed limit applies uniformly. The paper's three-stage batch delete is replaced by one job per deleted node (our locks make concurrent jobs safe).

## ADR-009 Kept out-lists after repair (REPAIRED state)
A local locate can miss in-neighbors. If we cleared `N_out(d)` after repair, those missed edges would lead to a dead end. We keep the list until `in_deg[d] == 0` and then detach. Missed edges are cleaned when a later repair rewrites that node (SALC uses every tombstoned node as `LD`).

## ADR-010 Ground truth precomputed from the trace
Recomputing brute-force ground truth inside the timed run would steal CPU from the measured threads. The trace is deterministic, so the live set after each round is known in advance; a separate tool computes per-round ground truth before the run, and the runner only compares.

## ADR-011 SALC compensations skip p and nodes already in C **[deviation]**
Greator Alg. 2 line 10 is `C ← C ∪ top-k_slot(S)`. Taken literally, a survivor equal to `p` (common: `v → p` is often a reverse edge) or already in `C` uses up a compensation slot without adding an edge. We take the top-k_slot of `S \ (C ∪ {p})`, so every compensation is a new edge. The `|D| · k_slot ≤ slot` bound of §5.1 still holds, so the light path still never exceeds R.

## ADR-012 α applied to unsquared distances
FreshDiskANN Alg. 3 removes p′ when `α · d(p*, p′) ≤ d(p, p′)` with `d` the L2 distance. We compute squared distances and compare `α² · d² ≤ d²`, which is the same rule. (DiskANN's code multiplies squared distances by α, which corresponds to a smaller effective α; we follow the paper.)

## ADR-013 Sanitizer builds use Homebrew LLVM on macOS
On macOS 26 / Darwin 25.4, Apple clang 17's sanitizer runtimes are broken: TSan crashes at startup inside the runtime (`__tsan::SlotLock`) and ASan hangs, both even for a trivial program. Homebrew clang 23 works (its TSan catches a planted race). `make tsan` and `make asan` use `/opt/homebrew/opt/llvm/bin/clang++` when it exists; Linux CI uses the system compiler. Release builds still use Apple clang.

## ADR-014 Fixed-rate latency reference: schedule if behind, actual start if idle
Search threads run open-loop at a fixed rate. Measuring every search from its scheduled start counts queueing correctly (no coordinated omission), but on macOS it also counts OS timer slack: a thread that sleeps until 200 µs before its slot often wakes later than the slot. In the first smoke runs every search started about 180 µs late regardless of version. Spinning for the last 2 ms instead removed the slack but made things worse: with more busy threads than performance cores, searches were pushed onto efficiency cores (service P50 rose about 3x). Rule now: if the thread was still busy with its previous search when the slot arrived, the latency counts from the slot (real queueing); if it was idle, it counts from the actual start (the wake-up lateness is the OS, not the index). Both the schedule and the service time are kept in the raw records, and the summary reports queueing separately.

The same investigation found a stray process (a hung Apple-clang ASan stress binary, see ADR-013) spinning one core for over an hour, during the static SIFT1M sweep and the first smoke suite. Those runs were redone after killing it, and every run now records the load average and the top CPU consumers at its start, and warns if the 1-minute load average is above 2.

## ADR-015 Equal-thread inline control in `rq1_saturated` (`inline_9t`)
*(Written down on 2026-11-28; the experiment file and its runs date from 2026-11-11/12. This entry records what the config and the runs' meta.json show.)*

`rq1_saturated.json` tests RQ1 when the search threads fill the machine. It was written for, and all of its runs so far come from, a 10-core Apple M4 (4 performance + 6 efficiency cores, 16 GB; `results/smoke_sift100k_rq1_saturated_*` and `results/smoke_sift100k_lowrecall_rq1_saturated_*`). With the smoke profile's 2 workers, background uses 7 search + 1 update + 2 workers = 10 threads, one per core, but inline only 7 + 1 = 8, leaving two cores idle. Inline then gets more CPU per thread than background, which favors inline on search latency for a reason that has nothing to do with where repair runs.

**Decision.** Add a third run, `inline_9t`: inline with search threads raised by W = 2 (9 search + 1 update = 10), so inline and background run the same total number of threads on the same cores. `inline` (7 search) stays, so both comparisons are available: same search load (`inline` vs `background`) and same total threads (`inline_9t` vs `background`). The search rate per thread is 2000/s (500 µs interval), lowered from 5000 because at 5000 background was chronically overloaded: M4 efficiency cores take about 400 µs per search and could not keep a 200 µs interval.

**Consequence.** `inline_9t` offers 9/7 of the search load of the other two runs, so its search latencies compare at equal threads, not equal search load. ADR-016 applies the same idea to SIFT1M (`inline_eqthreads`).

## ADR-016 SIFT1M RQ1 on the development Mac: thread counts, equal-thread controls, update-heavy rate

**Machine.** Apple M5 Pro MacBook Pro (Mac17,9), 24 GB. 15 physical cores in two tiers: macOS reports 5 "Super" cores (fastest) and 10 "Performance" cores (slower); there is no efficiency tier on this chip. macOS cannot pin threads, so which tier a thread gets varies run to run, and most threads in every run below land on the slower tier.

**Profile.** `full_sift1m_mac` is `full_sift1m` with 30 rounds instead of 100, as a shortened first pass; everything else is the same. The 100-round runs stay for the Linux machine.

**Threads (search + update + workers; all ≤ 15 physical cores, so no search threads were lowered).**

| Experiment | Run | Search | Update | Workers | Total |
|---|---|---|---|---|---|
| `rq1_main_eqthreads` | inline, lazy_only | 8 | 1 | 0 | 9 |
| | background | 8 | 1 | 4 | 13 |
| | inline_eqthreads | 12 | 1 | 0 | 13 |
| `rq1_update_heavy_eqthreads` | inline | 7 | 1 | 0 | 8 |
| | background | 7 | 1 | 4 | 12 |
| | inline_eqthreads | 11 | 1 | 0 | 12 |

**Equal-thread controls.** Background uses W extra worker threads, so on a machine with idle cores it gets more CPU than inline. `inline_eqthreads` raises inline's search threads by W, giving both versions the same total thread count (the same idea as `inline_9t` in `rq1_saturated`). This is how we balance the uneven core split: we cannot control which tier each thread lands on, but we can give both versions the same number of threads competing for the same cores. The controls live in separate experiment files (`rq1_main_eqthreads.json`, `rq1_update_heavy_eqthreads.json`), so `rq1_main.json`, `rq1_update_heavy.json` and the smoke runs keep their meaning. `rebuild` is left out (recall reference, not a latency competitor).

**Update-heavy search rate: kept at 2000 searches/s per thread.** The rate was tuned on SIFT100K, so we ran 3-round calibrations of update-heavy background and `inline_eqthreads` on SIFT1M (`results/calib_full_sift1m_mac_update_heavy_*`) with the rule: if search queueing P99 exceeds search service P99, lower the rate. At 2000, 1000 and 500 searches/s per thread, both versions had queueing P99 = 0 µs against service P99 of 213–369 µs, except the first background run at 2000 (`.../background_q2000/20261128T015515Z`): queueing P99 41.7 ms against service P99 0.32 ms. That run's queueing came from a single ~120 ms window (t ≈ 9.54 s) in which all seven search threads, the update thread and three of the four workers stalled together, while one cheap repair on worker 2 took 140 ms (median 1 ms). The repeat at 2000 (`.../20261128T015820Z`) had no stall (queueing P99 0, response P99.9 338 µs), and lowering the rate did not change queueing, so the stall was not caused by load and lowering the rate would not remove it. We therefore kept 2000 for every version. The stall's cause (an OS-level pause, or a lock convoy around a node near the frozen start node that every greedy search passes) is open; finding out needs lock-hold instrumentation, which is a code change.

**Calibration also showed** that inline sustains only about 1000–1150 update ops/s on SIFT1M (update lag P50 4–6 s), well below the configured 2000 (rq1_main) and 3000 (update-heavy), so inline rounds take about twice as long as background rounds. Report achieved against configured update rate next to latency.

## ADR-017 RQ1 at equal update rate on SIFT1M: 800 updates/s for every version
**Problem.** In `rq1_main_eqthreads` (ADR-016) every version was offered 2000 updates/s, but inline repairs on the update thread and only achieved about 880/s over the run, while background achieved the full 2000. Background therefore did about 2.3x more updates alongside the same searches, so the search-latency comparison was not at equal work.

**Decision.** `rq1_main_eqrate.json` is `rq1_main_eqthreads` (inline, background, `inline_eqthreads`) with `update_ops_per_sec` set to the same value for every version, at a rate inline can sustain. Rule fixed beforehand: run a 3-round check at 800/s (`calib_rq1_main_u800.json`, inline and `inline_eqthreads`); if either reaches less than 95% of 800, use 700. Achieved rate = round ops / (round span − round-end probe time), summed over rounds.

**Check result** (`results/full_sift1m_mac_calib_rq1_main_u800_*`, 2026-11-28, AC power, no busy process): inline 800/s and `inline_eqthreads` 800/s in each of the 3 rounds (100%), update lag P50 0 and 22 µs. **Rate: 800.**

**Caveat, known before the runs.** Inline's capacity falls as rounds go on: in last night's saturated inline run (`results/full_sift1m_mac_rq1_main_eqthreads_inline/20261128T032713Z`, offered 2000) the per-round achieved rate went from 1362/s in round 1 to 795–807/s in rounds 25–30. A 3-round check only sees the fast early rounds, so at 800 inline is expected to run at its limit near the end of 30 rounds and may fall slightly behind there (update lag rising). The report gives achieved against configured rate per run and per round so this is visible; a rate with headroom over the whole run would be about 700. The 100-round Linux runs need the check done over the full run length, not 3 rounds.
