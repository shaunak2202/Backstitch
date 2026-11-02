# Algorithms (paper-accurate pseudocode)

Transcribed from the PDFs in `docs/papers/`. Each block cites the paper, algorithm number and section. Notation follows the source paper; the "Our use" notes say where Backstitch departs from it (each departure is also an entry in `docs/decisions.md`).

Shared notation: `N_out(p)` out-neighbors of `p`, `d(a,b)` L2 distance, `R` out-degree bound, `L` search list size, `LD` set of deleted (tombstoned) nodes.

---

## 1. FreshDiskANN (Singh et al., arXiv 2105.09613)

### 1.1 GreedySearch: Algorithm 1 (§3.1)

```
GreedySearch(s, x_q, k, L):            // L ≥ k
  L ← {s};  V ← ∅
  while L \ V ≠ ∅:
    p* ← argmin_{p ∈ L\V} ||x_p − x_q||
    L ← L ∪ N_out(p*);  V ← V ∪ {p*}
    if |L| > L: keep the L points of L closest to x_q
  return [closest k points from L; V]
```

The paper's last line says "closest k points from V"; since every point of the final L has been visited, both readings give the same set. With lazy delete (§4.2) the search "uses nodes in the DeleteList for navigation, but filters them out from the result set".

**Our use:** deleted nodes stay in L and V for routing and are filtered from the returned top-k (rule 4). The result list is the k closest *live* entries in L.

### 1.2 RobustPrune: Algorithm 3 (§4.1)

```
RobustPrune(p, V, α, R):              // α ≥ 1
  V ← (V ∪ N_out(p)) \ {p}
  N_out(p) ← ∅
  while V ≠ ∅:
    p* ← argmin_{p' ∈ V} d(p, p')
    N_out(p) ← N_out(p) ∪ {p*}
    if |N_out(p)| = R: break
    for p' ∈ V:
      if α · d(p*, p') ≤ d(p, p'): remove p' from V
```

With α = 1 this is the SNG rule (the same as Wolverine's EdgeTrim, §5.1 below). CONDA's MRNGPrune (CONDA Algorithm 1) is the same rule with strict `<`.

### 1.3 Insert: Algorithm 2 (§4.1)

```
Insert(x_p, s, L, α, R):
  [L, V] ← GreedySearch(s, x_p, 1, L)
  N_out(p) ← RobustPrune(p, V, α, R)
  foreach j ∈ N_out(p):
    if |N_out(j) ∪ {p}| > R:
      N_out(j) ← RobustPrune(j, N_out(j) ∪ {p}, α, R)
    else:
      N_out(j) ← N_out(j) ∪ {p}
```

Locking (§4.1): "lock-based concurrency control to guard access to N_out(p) for a node p".

**Our use:** identical in every version (rule 3). Deleted nodes are removed from V before pruning, so an insert never picks a deleted neighbor (rule 4). Reverse edges use Greator's relaxed limit R′ (§3.2 below) when enabled: prune only when `|N_out(j) ∪ {p}| > R′`, and prune down to R.

### 1.4 Delete consolidation: Algorithm 4 (§4.2)

```
Delete(LD, R, α):
  foreach p ∈ P \ LD with N_out(p) ∩ LD ≠ ∅:
    D ← N_out(p) ∩ LD
    C ← N_out(p) \ D
    foreach v ∈ D: C ← C ∪ N_out(v)
    C ← C \ D
    N_out(p) ← RobustPrune(p, C, α, R)
```

Lazy delete (§4.2): a deleted point goes on a DeleteList "without changing the graph"; consolidation runs after "1–10% of the index size" has been deleted. This O(|V|) scan is what CONDA's local search replaces. Greator's heavy fallback (§3.1 lines 12–18) is the per-node body of this loop.

### 1.5 Static build (Vamana)

FreshDiskANN §5 starts from "static Vamana indices … built by making two passes of refinement over the dataset" (the DiskANN build): start from a random R-regular graph, set `s` to the medoid, then for each point in random order run GreedySearch from `s`, RobustPrune the visited set, and add reverse edges as in Insert. Pass 1 uses α = 1, pass 2 uses the target α.

**Our use:** the same two passes, run in parallel with per-node locks (as DiskANN's in-memory build does).

---

## 2. CONDA (Lee and Kim, PVLDB 19(11), 2026)

### 2.1 Delete: Algorithm 4 (§4.4)

```
Delete(G, d, R, L_d, k_d, c):
 1  [L, V] ← GreedySearch(G, x_d, L_d)
 2  T ← top-k_d nodes in V sorted by ascending δ(x_d, ·)        // replacement pool
 3  N′_in(d) ← {u ∈ V | d ∈ N_out(u)}                          // in-neighbors found locally
 4  for u ∈ N′_in(d):
 5    C_u ← the c closest nodes to x_u in T
 6    N_out(u) ← (N_out(u) ∪ C_u) \ {d}                         // in-neighbor rewiring
 7  for w ∈ N_out(d):
 8    C_w ← the c closest nodes to x_w in T
 9    for y ∈ C_w:
10      N_out(y) ← N_out(y) ∪ {w}                               // in-edge supplement
11  for any updated node v with |N_out(v)| > R:
12    sort N_out(v) by ascending δ(x_v, ·)
13    [S, _] ← CRNGPrune(G, x_v, N_out(v), R)
14    N_out(v) ← S
15  return G′
```

Defaults (§5.1.3): R = 32, L = 64, α = 1.2, **L_d = 128, k_d = 50, c = 3**.

The paper's two goals here (§4.1 G3): "affected nodes for deletion must be identified without O(|V_t|) graph-wide scans". Lines 1–3 achieve that. They can miss in-neighbors that the search does not visit (§2.2.2 says the same of IPVamana: "greedy search may miss some in-neighbors, leaving dangling edges").

**Our use: only lines 1–3 (the locate step).** Lines 4–6 are replaced by Greator SALC (cheap fix) and lines 7–10 by Wolverine++ (careful fix). Lines 11–14 use RobustPrune, not CRNGPrune, because our base graph is Vamana. We also keep an exact full-scan locate for tests, and report how many in-neighbors lines 1–3 miss.

### 2.2 Lazy deletion (§4.5.2)

"CONDA implements lazy deletion by encoding deletion status directly in the node vector using a sentinel value … if the sentinel is detected, the edge is removed from the adjacency list." Freed locations go to a pool and are reused by later inserts.

**Our use:** a separate tombstone flag; searches never remove edges; no slot reuse in v1. See `CLAUDE.md` "Known deviations".

### 2.3 Concurrency control (§4.5.3)

"Search threads acquire a shared lock on the adjacency list … For updates, we employ per-node exclusive locks that protect only modified adjacency lists … each operation acquires at most O(R + 2k_d) locks."

### 2.4 In-degree analysis (§3.2)

- §3.2.1 isolated nodes: in-degree 0, unreachable; "a 1% isolation ratio leads to a 5.1% recall drop" (FreshVamana).
- §3.2.2 **antihubs: in-degree ≤ τ_low = R/8; superhubs: in-degree ≥ τ_high = 4R.** Both under-perform mid-degree nodes.

**Our use:** the in-degree histogram metric uses these two thresholds. The in-degree trigger and the router's "at risk" test start from τ_low = R/8. Note: CONDA itself repairs on every delete; it has **no trigger**. The trigger is our design, motivated by this section (see `docs/decisions.md` ADR-003).

### 2.5 Not used

CRNGPrune (Algorithm 2) and CONDA Insert (Algorithm 3, in-neighbor candidate expansion with β) are not used: inserts are plain FreshDiskANN inserts in every version.

---

## 3. Greator (Yu et al., PVLDB 19, 2026)

### 3.1 SALC: Algorithm 2 (§5.1)

```
SALC(G, LD, V_affected, R, T):
 1  foreach p ∈ V_affected:
 2    D ← N_out(p) ∩ LD                           // deleted neighbors
 3    C ← N_out(p) \ D                            // candidate set
 4    if |D| < T:                                 // lightweight repair
 5      slot ← R − |C|
 6      k_slot ← max(⌊slot / |N_out(p)|⌋, 1)
 7      foreach v ∈ D:
 8        S ← N_out(v) \ LD
 9        sort S by distance to v ascending
10        C ← C ∪ top-k_slot nodes of S
11      N_out(p) ← C
12    else:                                       // heavy repair = FreshDiskANN Alg. 4 body
13      foreach v ∈ D:
14        C ← C ∪ (N_out(v) \ LD)
15      if |C| > R:
16        N_out(p) ← Prune(C, R)
17      else:
18        N_out(p) ← C
```

Default **T = 2** (§5.1). `|N_out(p)|` on line 6 is the out-degree before the deleted neighbors are removed. The paper shows `|D| · k_slot ≤ slot`, so the light path never exceeds R and never prunes.

Figure 7 example (§5.1, Examples 1 and 2): R = 3, `N_out(v0) = {v1, v2, v3}`, `v1` deleted, `N_out(v1) = {v4, v5, v6}`, `v5` closest to `v1`. Naive repair (Algorithm 1) has 5 candidates and prunes to `{v2, v3, v5}`. SALC: C = {v2, v3}, slot = 1, k_slot = max(⌊1/3⌋, 1) = 1, adds v5 → `{v2, v3, v5}` with no pruning.

**Our use:** `LD` is the set of all tombstoned nodes at the time the job runs. `V_affected` is CONDA's locate result `N′_in(d)` (live nodes only). Candidates equal to `p` are dropped (no self loops). Prune on line 16 is RobustPrune with the index α.

### 3.2 Relaxed neighbor limit (§6)

"Each node's neighbors are constrained by … a strict neighbor limit R and a relaxed neighbor limit R′ … During pruning, the strict limit is enforced … When adding reverse edges to a node, the relaxed limit is applied, allowing up to R′ neighbors before pruning is triggered." Default **R′ = R + 1**.

**Our use:** adjacency arrays are sized R′. Every prune targets R. Reverse-edge additions (insert, Wolverine in-edges) prune only above R′.

---

## 4. Wolverine (Liu, Zheng et al., PVLDB 18(7), 2025)

Wolverine gives no numbered algorithm boxes; the pseudocode below is transcribed from the prose of §2.1 and §4.1–§4.4.

### 4.1 EdgeTrim (§2.1)

```
EdgeTrim(p, C, θ_d):
  V ← ∅
  while C ≠ ∅ and |V| < θ_d:
    p* ← argmin_{c ∈ C} d(c, p)
    V ← V ∪ {p*}
    C ← C \ ({p*} ∪ {p' ∈ C | d(p', p*) < d(p', p)})
  return V
```

This is RobustPrune with α = 1 (strict `<`).

### 4.2 Wolverine (§4.1)

```
Delete p:
  remove in-edges and out-edges of p
  foreach p_out ∈ N_out(p):
    C ← kANN search for x_{p_out} from s, C_s results
    V ← EdgeTrim(p_out, C \ {p_out}, δ_in)
    foreach v ∈ V:
      N_out(v) ← N_out(v) ∪ {p_out}
      if |N_out(v)| > θ_d: N_out(v) ← EdgeTrim(v, N_out(v), θ_d)
```

### 4.3 Wolverine+ (§4.2)

Same as Wolverine, except: remove in-edges of p but **keep its out-edges** until the end; the candidate set is `Hop2(p)` (2-hop neighbors of p), sampled uniformly to C_s nodes if larger, shared by all `p_out`; finally delete p's out-edges and p.

### 4.4 Wolverine++ (§4.3–§4.4)

Candidate region for edge (p, p_out) (§4.3):

```
CR(p, p_out) = { x | d(x,p) > d(p,p_out)                          // stay untouched by the deletion
                   ∧ d(x,p_out) < d(p,p_out)                      // ensure successful connection
                   ∧ d²(x,p_out) + d²(p,p_out) > d²(x,p) }        // angle x–p_out–p is acute
```

Procedure (§4.4):

```
Wolverine++ delete p:
  remove in-edges of p (keep out-edges for now)
  foreach p_out ∈ N_out(p):
    C ← {u ∈ N_out(p) | d(u, p_out) < d(p, p_out)}    // relaxed init; "at least p_out itself"
    foreach c ∈ C (in insertion order, C grows as we go):
      foreach x ∈ N_out(c):
        if x ∈ CR(p, p_out) and x ∉ C: C ← C ∪ {x}
        if |C| = C_s: stop expanding
    if C ∩ CR(p, p_out) = ∅: skip p_out                 // "does not add in-edges for p_out"
    V ← EdgeTrim(p_out, C \ {p_out}, δ_in)
    foreach v ∈ V:
      N_out(v) ← N_out(v) ∪ {p_out}
      if |N_out(v)| > θ_d: N_out(v) ← EdgeTrim(v, N_out(v), θ_d)
  delete out-edges of p and p
```

Defaults (§5.1): **δ_in = 32, C_s = 2 · δ_in**. §5.3 uses δ_in = 24 in the update-rate study.

Batch concurrency (§4.4): stage 1 removes in-edges per node (one thread per node), stage 2 runs one thread per deleted node, stage 3 frees memory.

**Our use:**
- "Remove in-edges of p" uses CONDA's locate (lines 1–3) instead of a scan, the same as the cheap fix.
- θ_d is our R; over-full nodes are trimmed with RobustPrune at the index α (not α = 1) only when they exceed R′, so the graph keeps the α-RNG property of its build. Selecting the new in-neighbors V uses `EdgeTrim` (α = 1) as in the paper.
- The relaxed init sets `p_out ∈ C` by definition (`d(p_out,p_out) = 0`). `p_out` is excluded from V by the `C \ {p_out}` in EdgeTrim. Deleted nodes are excluded from C (a deleted node cannot be a useful in-neighbor).
- The skip test ("CR contains no nodes") is read as "no node of CR was found during expansion".
- We run one job per deleted node, not the paper's three-stage batch; our per-node locks make concurrent jobs safe.

---

## 5. SPFresh (Xu et al., SOSP 2023)

No graph algorithm is taken. The architecture (§4.2): a foreground Updater does the cheap in-place step and returns; a background Local Rebuilder "maintains a job queue for split, merge, and reassign jobs and dispatches jobs to multiple background threads"; the two form "a feed-forward pipeline, where Updater is the producer of requests to the Local Rebuilder". Backstitch maps Updater → `delete()` (tombstone and enqueue) and Local Rebuilder → the repair worker pool.
