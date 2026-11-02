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
