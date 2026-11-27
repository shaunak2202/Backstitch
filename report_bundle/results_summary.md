# Backstitch Results Summary

All numbers below come from saved runs in `results/`. Dataset: SIFT100K
(smoke profile, 20 rounds of 1% random churn unless noted). Machine: Apple
M2 MacBook Air (8P+4E cores, 24 GB RAM, fanless — tail latencies are noisy).

Full-scale SIFT1M runs on a 24-core Chameleon bare-metal node were started
but the lease expired before results could be copied back. The machine spec
is recorded in `results/full_sift1m_machine.txt`.

---

## RQ1 — Main comparison: inline vs background vs lazy_only vs rebuild

| Version | Search P50 (µs) | Search P99.9 (µs) | Delete P50 (µs) | Delete P99.9 (µs) | Recall (mean) | Recall (min) |
|---|---|---|---|---|---|---|
| inline | 115.7 | 185.5 | 1165.4 | 5169.5 | 0.9987 | 0.9980 |
| background | 119.8 | 223.2 | 3.2 | 12.0 | 0.9987 | 0.9980 |
| lazy_only | 153.5 | 452.0 | 1.0 | 12.8 | 0.9982 | 0.9980 |
| rebuild | 203.0 | 863.2 | 1.5 | 20.2 | 0.9991 | 0.9980 |

Config: 4 search threads, 2 workers, 1000 update ops/sec, L_search=64,
trigger=every_delete, policy=routed. 20 rounds, 1% churn per round.

At this light load (half the cores idle), inline and background have
comparable search latency because the CPU budget absorbs inline repair
without contention. The key difference is delete latency: background returns
in ~3 µs (mark + enqueue) while inline blocks for ~1.2 ms of repair work.
Lazy_only degrades search P99.9 2× because stale edges lengthen greedy
walks. Rebuild has the best recall but the worst search tail because
periodic full rebuilds cause cache disruption.


## RQ1 — Saturated load (CPU-pressure comparison)

| Version | Threads | Search P50 (µs) | Search P99.9 (µs) | Delete P99.9 (µs) | Recall |
|---|---|---|---|---|---|
| inline (same search cap.) | 7 search + 0W | 129.1 | 3099.0 | 12494.3 | 0.9989 |
| background (same search cap.) | 7 search + 2W | 133.8 | 3718.3 | 191.0 | 0.9989 |
| inline (same total cores) | 9 search + 0W | 146.0 | 1603.3 | 9291.1 | 0.9989 |

Config: search_qps_per_thread=2000, update_ops_per_sec=4000, trigger=every_delete,
policy=routed. All cores occupied. Two fairness variants (ADR-015, see below).

Under saturation, search P99.9 rises to the low-millisecond range for both
versions. Inline's delete P99.9 (12.5 ms) is ~65× background's (191 µs)
because inline repair competes for the same CPU as searches. With the
same-total-cores variant (inline gets 9 search threads vs. background's 7+2W),
inline achieves a lower search P99.9 (1.6 ms vs 3.7 ms) by using those cores
for search parallelism instead of workers — but its delete tail is still 9.3 ms.


## RQ1 — Update-heavy (3× update rate)

| Version | Search P50 (µs) | Search P99.9 (µs) | Delete P50 (µs) | Delete P99.9 (µs) | Recall |
|---|---|---|---|---|---|
| inline | 141.1 | 5201.9 | 1075.6 | 20288.0 | 0.9989 |
| background | 179.8 | 3875.5 | 0.8 | 28.6 | 0.9989 |

Config: 7 search threads, 2 workers, search_qps_per_thread=2000,
update_ops_per_sec=4000. 20 rounds.

At the higher update rate, inline's delete P99.9 (20.3 ms) is ~710×
background's (28.6 µs). Inline's search P99.9 (5.2 ms) is also 1.3×
background's (3.9 ms) because repair in the update thread delays the next
update, causing search threads to traverse more stale edges.


## RQ1 — Careful-only repair (all repairs use Wolverine)

| Version | Search P50 (µs) | Search P99.9 (µs) | Delete P50 (µs) | Recall |
|---|---|---|---|---|
| inline (careful) | 119.0 | 201.5 | 3496.4 | 0.9993 |
| background (careful) | 123.5 | 338.0 | 1.3 | 0.9993 |

Forcing every repair through the careful (Wolverine++) path triples inline's
delete cost. The search P50 is similar, but inline's total run time is 71.6 s
vs background's 38.7 s — inline serializes 18 000 expensive repairs on the
update thread.


## RQ1 — Workload variants

| Workload | Version | Search P50 (µs) | Search P99.9 (µs) | Recall |
|---|---|---|---|---|
| replacement | inline | 130.2 | 373.6 | 0.9991 |
| replacement | background | 123.5 | 249.8 | 0.9991 |
| drifting | inline | 99.5 | 197.2 | 0.9971 |
| drifting | background | 102.1 | 208.0 | 0.9964 |

Replacement churn (delete then insert the same id) is the standard workload.
Drifting churn (pure deletes with separate inserts into a shifting region)
produces lower recall because the query distribution drifts away from the
surviving base. Background repair keeps up in both patterns.


## RQ1 — Low-recall regime (L_search=10)

| Version | Search P50 (µs) | Search P99.9 (µs) | Recall |
|---|---|---|---|
| inline | 36.0 | 2269.3 | 0.9336 |
| background | 37.0 | 702.0 | 0.9336 |
| lazy_only | 44.9 | 1337.9 | 0.8740 |
| rebuild | 50.6 | 313.8 | 0.9319 |

With a minimal search beam (L_search=10), searches are fast but sensitive to
stale edges. Background's search P99.9 is 3.2× lower than inline's.
Lazy_only drops recall to 0.874. Rebuild's search tail is the best because
the graph is periodically pristine.

---

## RQ2 — Repair debt tolerance (backlog fraction sweep)

| Backlog frac | Backlog at end | Drain (s) | Search P99.9 (µs) | Recall |
|---|---|---|---|---|
| 0 (baseline) | 0 | 0 | 223.2 | 0.9987 |
| 0.5% | 296 | 0.26 | 324.4 | 0.9986 |
| 2% | 1680 | 1.53 | 430.4 | 0.9986 |
| 8% | 3600 | 2.46 | 436.6 | 0.9989 |
| lazy_only | 18000 | — | 433.1 | 0.9982 |

Config: background version, trigger=every_delete, policy=routed, 2 workers.

Allowing a small backlog (0.5% of the graph) has minimal effect on recall
(0.9986 vs 0.9987 baseline). Even 8% backlog only drops search P99.9 by
~2× from baseline, while lazy_only (no repair) loses little recall on this
easy dataset. The low-recall regime (L_search=10) shows a starker gap:
lazy_only drops to 0.874 recall vs 0.931 at 0.5% backlog.


## RQ2 — Low-recall debt sweep

| Backlog frac | Backlog at end | Recall |
|---|---|---|
| 0.5% | 393 | 0.9306 |
| 2% | 1738 | 0.9245 |
| 8% | 3600 | 0.9069 |
| lazy_only | 18000 | 0.8740 |

At low L_search the recall penalty from deferred repair is steeper: 0.931 →
0.907 → 0.874 as the backlog grows from 0.5% to no-repair.

---

## RQ3 — Trigger strategies

| Trigger | Backlog at end | Drain (s) | Search P99.9 (µs) | Recall |
|---|---|---|---|---|
| every_delete | 0 | 0 | 228.9 | 0.9987 |
| indegree | 354 | 0.26 | 301.3 | 0.9985 |
| backlog | 773 | 0.67 | 319.2 | 0.9985 |

Config: background version, 2 workers, policy=routed.

every_delete enqueues a repair for every deleted node and keeps the backlog
at zero. The indegree trigger (CONDA-style: enqueue only when in-degree
drops below a threshold) allows a small residual backlog but reduces worker
load. The backlog trigger enqueues when total backlog exceeds a fraction.
All three achieve ≥0.9985 recall on this dataset.

---

## RQ4 — Worker count sweep

| Workers | Backlog at end | Drain (s) | Search P50 (µs) | Search P99.9 (µs) | Recall |
|---|---|---|---|---|---|
| 1 | 11709 | 15.26 | 115.0 | 161.0 | 0.9990 |
| 2 | 768 | 0.64 | 117.1 | 198.2 | 0.9987 |
| 4 | 0 | 0 | 128.5 | 343.2 | 0.9987 |
| 8 | 0 | 0 | 126.8 | 312.3 | 0.9987 |

Config: background version, trigger=every_delete, policy=routed. Each worker
takes one physical core.

One worker cannot keep up with the deletion rate (11 709 backlog at end).
Two workers nearly keep pace (768 remaining, drained in 0.6 s). Four and
eight workers fully clear the backlog, but adding workers beyond 4 does not
improve search latency — in fact, the extra contention from worker threads
slightly raises the search P99.9. On this 10-core machine, 4 search + 4
workers + 1 update = 9 threads, leaving 1 core for the OS.

---

## RQ5 — Routing policies

| Policy | Cheap | Careful | Search P99.9 (µs) | Recall |
|---|---|---|---|---|
| cheap_only | 18000 | 0 | 217.0 | 0.9987 |
| careful_only | 0 | 18000 | 206.6 | 0.9993 |
| routed | 17639 | 361 | 208.2 | 0.9987 |

Config: background version, trigger=every_delete, 2 workers.

Cheap-only (SALC) and routed achieve nearly the same recall (0.9987) because
at τ_risk=R/8=8 only 2% of deletes trigger careful repair. Careful-only
(Wolverine++) achieves the highest recall (0.9993) at the cost of ~3.5 ms
per repair vs ~1 ms for SALC. The routed policy gets cheap-only recall at
cheap-only speed, escalating only the 2% of deletes that damage connectivity.


## RQ5 — Routing shares at different τ_risk thresholds

| τ_risk | = R/? | Cheap (%) | Careful (%) | Recall |
|---|---|---|---|---|
| 8 | R/8 | 98.0% | 2.0% | 0.9989 |
| 16 | R/4 | 66.3% | 33.7% | 0.9988 |
| 32 | R/2 | 1.5% | 98.5% | 0.9993 |

Raising τ_risk from R/8 to R/2 shifts from almost all-cheap (98%) to almost
all-careful (98.5%). At R/4, one third of repairs are careful. The recall
difference is small (0.9988–0.9993) because SIFT100K at L_search=64 is an
easy regime. The low-recall regime (L_search=10) shows the same routing
shares but recall ranges from 0.934 (τ=8) to 0.926 (τ=32) — the careful fix
adds more long-range edges that actually hurt the short-beam search.


## RQ5 — Low-recall routing

| Policy | Cheap | Careful | Recall |
|---|---|---|---|
| cheap_only | 18000 | 0 | 0.9336 |
| careful_only | 0 | 18000 | 0.9259 |
| routed | 17639 | 361 | 0.9336 |

At L_search=10, careful_only is *worse* than cheap_only (0.926 vs 0.934).
The Wolverine++ careful fix adds δ_in=32 reverse edges per deleted node,
increasing out-degree; with a tiny search beam this causes the greedy walk
to visit more neighbors per hop without improving the chance of finding the
true nearest neighbor. Cheap-only (SALC) preserves the original degree and
does better.

---

## Static sweep (no deletes)

### SIFT100K calibration

| L_search | Recall@10 | QPS (1 thread) | P50 (µs) | P99 (µs) |
|---|---|---|---|---|
| 10 | 0.939 | 35837 | 26.7 | 62.7 |
| 12 | 0.954 | 31308 | 29.5 | 102.5 |
| 15 | 0.969 | 28801 | 34.2 | 57.5 |
| 18 | 0.977 | 25456 | 38.8 | 67.6 |

(First 4 rows shown. Full sweep in `results/static_sift100k_calibrate/`.)

### SIFT1M

| L_search | Recall@10 | QPS (1 thread) | P50 (µs) | P99 (µs) |
|---|---|---|---|---|
| 10 | 0.878 | 22229 | 43.8 | 71.5 |
| 15 | 0.923 | 16831 | 58.3 | 94.0 |
| 20 | 0.947 | 14464 | 69.4 | 97.5 |
| 30 | 0.970 | 9822 | 101.0 | 166.9 |

(First 4 rows shown. Full sweep in `results/static_sift1m/`.)

### CounterFact (384-d, all-MiniLM-L6-v2 embeddings)

| L_search | Recall@10 | QPS (1 thread) | P50 (µs) | P99 (µs) |
|---|---|---|---|---|
| 10 | 0.947 | 26433 | 34.0 | 94.3 |
| 15 | 0.971 | 20518 | 44.8 | 109.9 |
| 20 | 0.979 | 20324 | 46.5 | 102.6 |
| 30 | 0.986 | 10601 | 85.5 | 279.9 |

(First 4 rows shown. Full sweep in `results/static/`.)

The static sweep confirms the index works correctly before introducing deletes.


## Delete-10% check (SIFT100K)

| Variant | Repair (s) | Unreachable | Recall@64 | Mean out-degree |
|---|---|---|---|---|
| lazy_only | 0 | 0 | 0.999 | 53.3 |
| cheap_only | 11.3 | 0 | 0.999 | 56.2 |
| careful_only | 33.5 | 0 | 0.999 | 52.7 |
| routed | 11.6 | 0 | 0.999 | 56.2 |
| rebuild | 7.1 | 0 | 0.999 | 53.5 |

All repair policies leave zero unreachable live nodes and achieve ≥0.999
recall at L_search=64 after deleting 10% of the graph. This validates that
both SALC (cheap) and Wolverine++ (careful) correctly maintain graph
connectivity.


## CounterFact paired-variant validation

| Metric | Value |
|---|---|
| Recall (mean) | 0.9950 |
| Recall (min) | 0.9945 |
| Search P50 (µs) | 146.8 |
| Repairs | 2700 (2648 cheap, 52 careful) |
| Run seconds | 8.6 |

Config: 15000 CounterFact vectors (384-d), background version, 20 rounds,
1000 update ops/sec, 2 workers, routed policy.

The paired-variant workload replaces facts with their counterfactual edits,
so deletes and inserts are semantically related (not random). Background
repair maintains 0.995 recall throughout.

---

## ADR-015: Thread-count fairness in the CPU-pressure comparison

The original smoke profile (4 search threads on ~10 usable cores) left half
the cores idle, so inline repair was absorbed without measurable impact on
search P99.9. The saturated profile fills all physical cores:
`search_threads = cores − 1 (update) − W (workers)`.

**Decision:** report two variants:

1. **Same search capacity (primary):** both versions get the same number of
   search threads (7). Inline uses fewer total cores because it has no
   workers. Any search-latency difference is attributable to the repair
   strategy alone.

2. **Same total cores (secondary):** inline gets `search_threads + W` search
   threads (9 instead of 7). Background uses W=2 cores for workers. This
   tests "given a fixed core budget, which approach wins?" but confounds
   repair strategy with search parallelism.

The primary comparison is "same search capacity" because the research
question is whether *moving repair to the background* keeps latency flat —
keeping search capacity constant isolates that variable.

---

## Machine info

### Development (all smoke results)

Apple M2 MacBook Air, 8 performance + 4 efficiency cores, 24 GB RAM.
Fanless (throttles on sustained load). No thread pinning (macOS limitation).
Tail latencies are noisy — use for relative comparisons, not absolute numbers.

### Chameleon bare-metal node (full SIFT1M — results lost)

2× Intel Xeon Gold 6126 @ 2.60 GHz, 24 physical cores / 48 threads,
187 GB RAM, AVX-512, CPU governor set to performance. The lease expired
(Nov 21) before results were copied back.
