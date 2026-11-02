# Background Repair for Graph Vector Indexes: project plan

Converted from the team's plan PDF (Oct 20, 2026). The two figures (system design and the 8-week roadmap) are only in the original PDF, which is listed in `docs/papers/README.md`.

## Summary

We will build a graph vector index where deletes return instantly and searches stay fast, because all repair work moves to a background worker.

The design takes one idea from each of four papers: SPFresh's background-repair architecture, CONDA's connectivity-aware trigger, Greator's cheap neighbor replacement, and Wolverine's targeted path repair. No existing system combines them.

The end result is one comparison: tail latency and recall over time for the same graph index with inline repair versus background repair. The goal is to show the background version stays flat with no loss in accuracy.

## Problem and motivation

Graph indexes repair inline: a delete is not finished until the broken search paths around it are fixed. A delete that strands many nodes is slow, and searches running at the same time can stall behind it.

This matters most where data changes constantly. In RAG and in memory for long-running AI agents, facts are added, replaced and removed all day, and every lookup must stay accurate. A nightly rebuild is not an option for a system that is answering queries right now.

SPFresh showed that moving repair to background threads kept tail latency flat for a cluster index over 100 days of updates. Graph indexes are usually more accurate than cluster indexes, but no paper has tested whether the same background design works for them. That is the gap this project fills.

## How the four papers combine

Each paper solves one part of the problem: SPFresh decides where repair happens, CONDA decides when, and Greator and Wolverine decide how.

| Paper | Role in our system | What we take from it |
|---|---|---|
| SPFresh (SOSP 2023) | Architecture | The foreground does the cheapest step and returns; a background worker repairs from a job queue |
| CONDA (PVLDB 2026) | Trigger | Repair when a node's connectivity is at risk, not after every single delete; lazy deletion in the foreground |
| Greator (PVLDB 2026) | Cheap fix | When only a few neighbors were deleted, swap in nearby replacements and skip the expensive pruning step |
| Wolverine (PVLDB 2025) | Careful fix | For harder cases, add a few short, well-placed edges into the nodes the delete stranded |

Note from the original plan: the CONDA details came from its abstract and summaries and had to be checked against the full paper before implementation. The full paper is now in `docs/papers/`, and `docs/algorithms.md` records what it actually says.

## Proposed design

The foreground only marks a node deleted and returns; everything that touches the graph's structure happens in the background.

Searches skip deleted nodes from the moment they are marked, so results stay correct while repair is pending. The trigger defers repair until a node's connectivity is at risk, and the router sends easy cases to Greator's cheap fix and hard ones to Wolverine's careful repair.

## Research questions

1. **Main question:** does background repair give a graph index stable tail latency under constant deletes, with recall equal to inline repair?
2. **Repair debt:** how far can repair fall behind before recall drops? While repair is pending, deleted nodes are hidden but not yet bypassed.
3. **Trigger:** which trigger works best: repair after every delete, when a node loses too many incoming links, or when the backlog passes a limit?
4. **Workers:** how many background workers keep up? SPFresh needed one background thread per two foreground threads for clusters; graph repair costs more per delete.
5. **Routing:** does choosing between Greator's cheap fix and Wolverine's careful fix per delete beat always using one?

## Experiments

The headline result is one chart: P99.9 search latency over time for inline repair versus background repair, with recall plotted beside it.

### Versions compared

| Version | Foreground delete | Repair |
|---|---|---|
| Lazy only | Mark deleted | None (baseline lower bound) |
| Inline repair | Mark deleted, repair before returning | Wolverine-style, immediate |
| Background repair | Mark deleted, return | Queued; cheap or careful fix by trigger |
| Periodic rebuild | Mark deleted | Full rebuild every N rounds (baseline upper bound on recall) |

### Workloads

- **Random churn:** each round deletes 1% of vectors and inserts 1% new ones, as in SPFresh and Wolverine.
- **Replacement-heavy:** facts are replaced by close variants, the pattern in agent memory and RAG.
- **Drifting:** time-ordered data where new items cluster around new topics, the case where SPFresh showed updates hurt most.

**Datasets:** SIFT1M and DEEP1M to start, the public benchmarks both graph papers use, plus a small embedded text-fact set for the replacement workload.

**Metrics:** 10-recall@10 against brute force, P50 and P99.9 search latency under concurrent load, delete latency, repair backlog size, and the count of unreachable nodes.

## Implementation plan

The core system takes about 8 weeks for two people, written in C++ or Rust so tail latency under concurrent threads is measured honestly. (Decision for this repo: C++20. See `CLAUDE.md`.)

The two halves meet at one interface: the pipeline calls repair(node) and the router decides which fix runs. Start the concurrency stress tests in week 3, before the pipeline is finished.

| Part | Owns | Papers drawn on |
|---|---|---|
| Part A (Shaunak) | Graph index core, lazy delete, CONDA trigger, Greator cheap fix | CONDA, Greator |
| Part B (teammate) | Background pipeline, job queue and workers, Wolverine careful fix, benchmark harness | SPFresh, Wolverine |

## Scope, risks and future work

The project is in-memory only. Greator's disk-page layout and SPFresh's SSD storage engine are out of scope; we take their algorithmic ideas, not their storage machinery.

| Risk | Mitigation |
|---|---|
| Concurrency bugs between searches and background repair | Per-node locks for writes, read-only searches, stress tests early |
| Python's interpreter lock distorts tail latency | Build the index and pipeline in C++ or Rust |
| Differences are small at 1M vectors | Also run at 10M, and report a small gap as a finding |
| Wolverine or CONDA details differ from our reading | Implement from each paper's pseudocode and check with the teammate who read it |

**Future work:** move the pipeline to disk with Greator's page-local writes, and test fused replace operations for agent memory.

## References

- Xu et al., SPFresh: Incremental In-Place Update for Billion-Scale Vector Search, SOSP 2023
- Liu, Zheng et al., Wolverine: Highly Efficient Monotonic Search Path Repair for Graph-based ANN Index Updates, PVLDB 18(7), 2025
- Lee and Kim, CONDA: A Connectivity-Aware Dynamic Index for Approximate Nearest Neighbor Search over Evolving Data, PVLDB 19(11), 2026
- Yu et al., A Topology-Aware Localized Update Strategy for Graph-Based ANN Index (Greator), PVLDB 19, 2026
- Singh et al., FreshDiskANN: A Fast and Accurate Graph-Based ANN Index for Streaming Similarity Search, arXiv 2105.09613, 2021 (base index; not in the original plan's reference list)
