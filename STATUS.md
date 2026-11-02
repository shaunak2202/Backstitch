# Status

## Done
- **Phase 0:** read all five papers (PDFs copied from `~/Downloads` into `docs/papers/`); `docs/algorithms.md`, `docs/design.md`, `docs/decisions.md`.
- **Phase 1:** dataset IO (fvecs/ivecs/bvecs/fbin/ibin, truncated range downloads), vectorizable L2, parallel two-pass Vamana build, GreedySearch, insert with relaxed R′, lazy delete (tombstone), per-node in-degree and dead-in-degree counters, save/load, brute-force ground truth (`bgr_gt`, agrees 100% with SIFT10K's published ground truth), `bgr_static` sweep, `scripts/download_data.py`.
- **Phase 2:** CONDA local locate plus an exact test mode, Greator SALC with the heavy fallback, Wolverine++, the three router policies, `Repairer::repair(job)`. Tests: invariants, Greator Figure 7 by hand, CR region, locate ⊆ exact, reachability and recall after a 10% delete. `bgr_delete_check` for the SIFT100K comparison.
- **Phase 3:** job queue, worker pool, three triggers, four versions behind `engine.version`. Stress test (`bgr_stress`) passes under TSan (all three triggers) and ASan+UBSan.
- **Phase 4:** deterministic random-churn, replacement and drifting traces; incremental per-round ground truth (tested equal to brute force every round); `bgr_run` with fixed-rate search threads, one update thread and W workers; per-round recall, backlog, BFS unreachable count and in-degree histogram; raw per-operation records; plots and README tables generated from `results/`.
- **Phase 5 (in progress):** profiles (`smoke_sift100k`, `full_sift1m`, `full_deep1m`) × experiment files for RQ1–RQ5; `scripts/run_experiments.py`; `scripts/run_all.sh`.

## Next
- Phase 1 static SIFT1M sweep, Phase 2 SIFT100K check, multi-minute TSan stress test on SIFT100K, smoke runs (blocked on the SIFT1M download until it finishes).
- Full SIFT1M and DEEP1M runs on the Linux machine: `scripts/run_all.sh`.

## Open questions
- The plan attributes the trigger to CONDA, but CONDA has none (ADR-003). The report wording needs to change; the implementation does not.
- The development machine reports itself as an Apple M5 Pro (5 performance + 10 efficiency cores), while CLAUDE.md describes a fanless MacBook Air. Every run records the machine it ran on; CLAUDE.md's hardware section may need updating.

## Deviations from the plan
- None to the versions, workloads, metrics or research questions.
- Inline uses the same router as background in RQ1 (CLAUDE.md); a second config matches the plan's "Wolverine-style" inline literally (ADR-004).

## Stretch goals (TODO, with a plan)
- **Text-fact replacement set.** Embed a small set of facts and their edited variants (e.g. 50K short statements from a public QA corpus, each with 1–3 paraphrased or value-changed edits) with an open sentence-embedding model, offline in Python, saved as `.fbin`. Feed it to the existing `replacement` trace generator by adding a "paired variants" mode that reads the variant vectors instead of adding Gaussian noise. Nothing in the C++ hot path changes.
- **10M runs.** SIFT10M (first 10M of SIFT1B, bvecs; ~1.3 GB range download) or DEEP10M (~3.8 GB, needs approval under rule 9). Memory at R=64: about 2.6 GB adjacency + vectors. Per-round ground truth with the incremental method is O(changed rows × queries) per round plus occasional per-query recomputes; budget a one-time ~1 h ground-truth pass on the Linux machine. Add a `full_sift10m` profile; no code changes expected beyond capacity (uint32 ids hold up to 4.29B).
