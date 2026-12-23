# Design

How Backstitch is put together. Algorithms are in `docs/algorithms.md`; the reasons behind non-obvious choices are in `docs/decisions.md` (ADR numbers in brackets).

## Rules

Code comments and the other docs refer to these by number.

1. No hand-written numbers. Results in the docs come from a saved run in `results/`.
2. Every run saves its config, seed, git commit, build flags, machine info and raw per-operation latencies.
3. Inline and background call the same repair functions, and inserts are the same in every version.
4. Searches never write to the graph. A deleted node is left out of results at once but is still used for routing until repair bypasses it. Inserts never pick a deleted node as a neighbor.
5. Recall is 10-recall@10 against brute force over the vectors that are live at that moment.
6. No Python in the timed path.
7. The slot of a deleted node is not reused.

## 1. Data layout

One `Index` object owns fixed-capacity arrays. Capacity is set at construction (initial points plus every insert in the trace), so arrays never move and no global lock is needed.

| Array | Type per node | Notes |
|---|---|---|
| `vectors` | `float[dim]`, 64-byte aligned rows | Written once by the inserting thread before the node is published; immutable after that (no slot reuse, rule 7). `uint8` (bvecs) data is converted to float on load. |
| `adj` | `uint32 count` + `uint32 ids[R′]` | Fixed stride `1 + R′`. Prunes target `R`; reverse-edge additions may fill up to `R′ = R + 1` (Greator §6). |
| `locks` | `std::atomic<uint32_t>` | Reader-writer spinlock, 4 bytes (§2). |
| `state` | `std::atomic<uint8_t>` | `EMPTY → LIVE → DELETED → REPAIRED → DETACHED` (§4). |
| `label` | `uint32` | External id (dataset row or trace label). Results return labels. |
| `in_deg` | `std::atomic<int32_t>` | Number of nodes (any state) whose list contains this node. |
| `dead_in` | `std::atomic<int32_t>` | Number of those in-neighbors that are tombstoned. Live in-degree = `in_deg − dead_in`. |

**Entry point.** Node 0 is a *frozen start node*: a copy of the medoid of the initial data, never returned in results and never deleted (as FreshDiskANN's implementation does with frozen points) [ADR-005]. It is repaired like any live node.

**Ids.** Internal ids are slots handed out by an atomic counter. Labels map to slots through a `label → slot` array owned by the update thread.

## 2. Locking

- Per-node RW spinlock in 4 bytes: bit 31 is the writer flag, the low bits count readers. Writers spin with backoff (`std::this_thread::yield` after a few hundred spins). Not `std::shared_mutex` (≈200 bytes on macOS) [ADR-006].
- **Searches** take a shared lock on a node only while copying its adjacency list into a local buffer, then release it. They never write graph state (rule 4). Vectors are read without locks because they are immutable once published.
- **Writers** take the exclusive lock on the one node whose list they change.
- **Invariant: a thread holds at most one node lock at a time.** Code that needs several lists (SALC reads the lists of deleted neighbors while changing `N_out(u)`) snapshots them first under shared locks, then takes the exclusive lock on `u`, re-reads `N_out(u)`, and retries if new deleted neighbors appeared. With one lock at a time, deadlock is impossible, and "ascending id order" holds trivially. `LockSet` (ascending-order multi-lock) exists for any future code that must hold several, and is covered by a test.
- Tombstones are set only under the node's exclusive lock and are permanent, so a thread holding a node exclusively and seeing it live knows it stays live until it unlocks.

## 3. Counters

Every change to `N_out(x)` happens under `lock(x)` and goes through one function that updates counters: an added target `w` gets `in_deg[w]++`, a removed one `in_deg[w]--`. When `x` is tombstoned, `delete(x)` adds `dead_in[w]++` for each `w ∈ N_out(x)`. Clearing a tombstoned node's list subtracts both. So at any quiescent point, `in_deg` and `dead_in` equal a full recount; a test checks this.

## 4. Node life cycle

```
EMPTY ──insert──▶ LIVE ──delete()──▶ DELETED ──repair job──▶ REPAIRED ──in_deg==0──▶ DETACHED
```

- **DELETED** ("hidden but not yet bypassed"): excluded from search results at once; its edges stay, so searches still route through it.
- **REPAIRED**: its job has run; every in-neighbor the locate step found no longer points to it. In-neighbors the local search missed may still point to it, so its out-list is kept as a bridge, and later repairs that touch those nodes clean the edge (SALC treats all tombstoned nodes as `LD`).
- **DETACHED**: `in_deg == 0`, so nothing can reach it; its out-list is cleared. Its slot could be reused in a later version (rule 7).

## 5. Foreground operations

| Operation | What it does | Versions |
|---|---|---|
| `search(q, k, L)` | GreedySearch (FreshDiskANN Alg. 1) from node 0; deleted nodes route but are filtered from the top-k; the start node is never returned | all |
| `insert(label, x)` | FreshDiskANN Alg. 2 with relaxed reverse-edge limit R′. Deleted nodes are dropped from the candidate set; the new list is written under `lock(p)` after re-checking tombstones | all, identical (rule 3) |
| `delete(label)` | Under `lock(d)`: state → DELETED, `dead_in[w]++` for `w ∈ N_out(d)`. Then the trigger decides what happens to the job (§7) | all |

## 6. The repair job and the one interface

```cpp
struct RepairJob {
  uint32_t node;          // internal id of the deleted node d
  uint32_t round;         // round in which d was deleted
  uint64_t enqueue_ns;    // steady-clock time the trigger released it
  Lane lane;              // Urgent or Deferred
};

struct RepairOutcome {      // returned for logging; never changes behavior
  Fix fix;                  // Cheap or Careful (router's choice)
  uint32_t in_found;        // |N′_in(d)| from the locate step
  uint32_t salc_light, salc_heavy, prunes, edges_added, outs_skipped;
  uint64_t duration_ns;
};

RepairOutcome Repairer::repair(const RepairJob& job);   // the only call the pipeline makes
```

`repair()` is called by the inline delete path and by background workers alike (rule 3). Inside:

1. **Locate** (CONDA Alg. 4 lines 1–3): GreedySearch from node 0 for `x_d` with `L_d`; `N′_in(d)` = visited live nodes whose list contains `d`. Test-only mode `Locate::Exact` scans every node instead.
2. **Route** (§8) → `Cheap` or `Careful`.
3. **Cheap fix** = Greator SALC (Alg. 2) over `V_affected = N′_in(d)`, with `LD` = all tombstoned nodes, threshold `T`, light path (no prune) or heavy path (RobustPrune).
4. **Careful fix** = Wolverine++ (§4.3–4.4): remove `d` from each `u ∈ N′_in(d)` without compensation, then for each live `w ∈ N_out(d)` build `C` inside `CR(d, w)`, pick up to `δ_in` new in-neighbors with EdgeTrim, add `v → w`, trim `v` with RobustPrune if `|N_out(v)| > R′`.
5. **Finish**: state → REPAIRED; if `in_deg[d] == 0`, clear its list → DETACHED.

The pipeline never looks inside `repair()`; Part A owns locate and the cheap fix, Part B owns the careful fix and everything outside `repair()`.

## 7. Triggers: when a job is released

The trigger runs in the deleting thread, right after the tombstone is set. It releases the job to the executor: the worker queue (`background`) or the calling thread (`inline`).

| Trigger | Rule | Parameter (default) |
|---|---|---|
| `every_delete` | Release `job(d)` at once. | none |
| `indegree` | Let `W = {w ∈ N_out(d) live}`. If some `w ∈ W` has live in-degree `≤ τ_trig` after this delete, release `job(d)` at once on the **Urgent** lane. Otherwise park it on the deferred list; when the deferred list reaches `defer_limit`, release all of it on the **Deferred** lane. | `τ_trig = R/8` (CONDA §3.2.2 antihub), `defer_limit = 1%` of the initial size; `defer_limit = ∞` gives the pure form (deferred deletes are never repaired) |
| `backlog` | Park every job. When the parked count reaches `B`, release all of them. | `B = 1%` of the initial size (CONDA §5.1.2 consolidates baselines at 1%; FreshDiskANN §4.2 says 1–10%) |

Workers take from the Urgent lane first. The backlog is the number of tombstoned nodes not yet REPAIRED (parked + queued + running), recorded every round.

Under `inline`, a released batch runs in the deleting thread before `delete()` returns, so with `backlog` an occasional delete pays for a whole consolidation, which is what the versions comparison should show.

## 8. Router: which fix runs

Signal (the same one as the in-degree trigger): `risk(d) = min_{w ∈ N_out(d), w live} live_in(w)`, read when the job runs.

| Policy | Rule |
|---|---|
| `cheap_only` | Always the cheap fix. |
| `careful_only` | Always the careful fix. |
| `routed` | **At risk** if `risk(d) ≤ τ_risk` → careful fix. **Easy** otherwise → cheap fix. |

Default `τ_risk = R/8` (CONDA §3.2.2). The intuition: when every out-neighbor of `d` keeps a healthy number of live in-edges, `d`'s removal only costs its in-neighbors a link, which SALC restores cheaply; when some out-neighbor is close to becoming an antihub, it needs new in-edges, which only Wolverine++ adds. Thresholds are config values, and RQ5 sweeps them.

Under the plan's version table, `inline` is "Wolverine-style". For RQ1 both `inline` and `background` use the same policy, so the default RQ1 config sets `routed` for both, and a second config sets `careful_only` for both to match the plan's table literally [ADR-004].

## 9. Versions (one config switch: `version`)

| `version` | `delete()` | Repair executor | Notes |
|---|---|---|---|
| `lazy_only` | Tombstone | none | Trigger and router ignored |
| `inline` | Tombstone, then run released jobs in the calling thread | the update thread | Delete latency includes repair |
| `background` | Tombstone, release to queue, return | `W` worker threads | |
| `rebuild` | Tombstone | none during rounds; full rebuild over live points every `N` rounds | Searches paused during rebuild (barrier); rebuild time reported separately, and those rounds are marked in the output |

## 10. Concurrency outside the graph

- Job queue: two `std::deque`s (Urgent, Deferred) under one `std::mutex` with a `condition_variable`. Job rates are thousands per second, so a mutex is not a bottleneck; keeping it simple makes TSan reports readable.
- Workers exit when told to stop and the queue is empty (`drain`) or immediately (`abort`), chosen by the runner.
- Stats are per-thread buffers merged after the run, so measurement does not add shared writes to the timed path.

## 11. Measurement (summary; details in the harness README)

- Rounds: the update thread applies round `r` of the trace while `S` search threads run. At the end of each round it runs a recall probe (fixed query subset, fixed `L_s`) against the precomputed ground truth for the live set after round `r` (rule 5), then records backlog, BFS-unreachable live nodes (BFS from node 0 over all edges, deleted nodes included as routers), and the in-degree histogram with antihub `≤ R/8` and superhub `≥ 4R` counts (CONDA §3.2.2).
- Ground truth is computed before the timed run by a multithreaded brute-force tool, from the same deterministic trace.
- Fixed-rate search threads record latency from the *scheduled* send time, so a stalled thread cannot hide its own backlog (coordinated omission).
- Every run directory holds `config.json`, `meta.json` (seed, git commit and dirty flag, compiler and flags, machine, core counts, thread counts), per-op latency files, and `rounds.csv`.
