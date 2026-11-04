# Status

## Done
- **Phase 0:** read all five papers (PDFs copied from `~/Downloads` into `docs/papers/`); `docs/algorithms.md`, `docs/design.md`, `docs/decisions.md`.
- **Phase 1:** dataset IO (fvecs/ivecs/bvecs/fbin/ibin, truncated range downloads), vectorizable L2, parallel two-pass Vamana build, GreedySearch, insert with relaxed R′, lazy delete (tombstone), per-node in-degree and dead-in-degree counters, save/load, brute-force ground truth (`bgr_gt`, agrees 100% with SIFT10K's published ground truth), `bgr_static` sweep, `scripts/download_data.py`.
- **Phase 2:** CONDA local locate plus an exact test mode, Greator SALC with the heavy fallback, Wolverine++, the three router policies, `Repairer::repair(job)`. Tests: invariants, Greator Figure 7 by hand, CR region, locate ⊆ exact, reachability and recall after a 10% delete. `bgr_delete_check` for the SIFT100K comparison.
- **Phase 3:** job queue, worker pool, three triggers, four versions behind `engine.version`. Stress test (`bgr_stress`) passes under TSan (all three triggers) and ASan+UBSan.
- **Phase 4:** deterministic random-churn, replacement and drifting traces; incremental per-round ground truth (tested equal to brute force every round); `bgr_run` with fixed-rate search threads, one update thread and W workers; per-round recall, backlog, BFS unreachable count and in-degree histogram; raw per-operation records; plots and README tables generated from `results/`.
- **Phase 5 (smoke scale):** profiles (`smoke_sift100k`, `full_sift1m`, `full_deep1m`) × experiment files for RQ1–RQ5 (plus the plan-literal careful-only RQ1 and RQ1 under replacement and drifting); `scripts/run_experiments.py`; `scripts/run_all.sh`. All 24 smoke runs done on the Mac; plots in `plots/smoke_sift100k/`, tables in README. DEEP1M downloaded (first 1M of Deep1B, 384 MB range request) but not run yet.
- Checks: static SIFT1M sweep (`results/static_sift1m/`), 10% delete on SIFT100K under each policy (`results/delete10_sift100k/`), locate miss rate vs L_d (`results/locate_sweep_sift100k/`), 5-minute TSan stress test on SIFT100K (passed on commit 10a65e1's code, now 6fb2c65; see `results/COMMIT_MAP.md`: no warnings, invariants hold, 0 rule-4 violations).

## What the smoke runs say so far (development numbers; see README tables for values)
Read these as hypotheses for the Linux runs, not results.
- **RQ1:** on this 15-core laptop, inline repair does *not* raise search tail latency; inline's P99.9 is slightly lower than background's, because background's two workers take two more cores. The difference shows in delete latency (inline P99 in milliseconds, background in microseconds) and update lag. Recall per round is identical, since both repair every delete before the round-end probe. Whether background's flat-latency claim matters likely depends on CPU headroom: with idle cores, inline repair is absorbed. The Linux runs should include a configuration where search threads use most cores.
- **RQ2:** lazy-only recall falls off after enough deletes accumulate; every repaired variant, even with 8% of the index pending, stays close to fully repaired.
- **RQ4:** one worker cannot keep up at 4x the update rate (backlog grows into the thousands); two nearly do; four clear it.
- **RQ5:** at τ_risk = R/8 the router sends only ~2% of deletes to the careful fix, so `routed` behaves almost like `cheap_only`. `careful_only` has slightly higher recall here.
- **Locate:** CONDA's L_d = 128 misses about a third of in-neighbors at R = 64 on SIFT100K (13% at L_d = 512). Most deleted nodes therefore stay REPAIRED (still referenced) rather than DETACHED.

## Next
- Full SIFT1M and DEEP1M runs on the Linux machine: `scripts/run_all.sh`.
- Decide (team): L_d and τ_risk defaults (see open questions), and whether RQ1 should add a CPU-saturated load profile.

## Open questions
- **L_d:** keep CONDA's default 128 (miss rate ~36% at R = 64), or raise it (e.g. 512, ~13%) at the cost of a longer locate? Paper defaults are starting points (CLAUDE.md), so this is a tuning decision, not a deviation.
- **τ_risk:** at R/8 the router rarely picks the careful fix. RQ5 could sweep τ_risk (e.g. R/8, R/4, R/2).
- **RQ1 load:** the smoke profile leaves about half the cores idle. A saturated profile (search threads = cores − 1 − W) would test the claim where it matters.
- The plan attributes the trigger to CONDA, but CONDA has none (ADR-003). The report wording needs to change; the implementation does not.
- The development machine reports itself as an Apple M5 Pro (5 performance + 10 efficiency cores), while CLAUDE.md describes a fanless MacBook Air. Every run records the machine it ran on; CLAUDE.md's hardware section may need updating.

## Measurement notes
- The first smoke suite was discarded: a stray process (a hung Apple-clang ASan binary) spun one core throughout, and the fixed-rate harness counted macOS timer slack as latency. Both fixed (ADR-014); the static sweep and the whole suite were rerun. Every run now records the load average and any process above 50% CPU.
- Two runs in the clean suite caught a browser tab above 50% CPU (`busy_processes` in their meta.json). Both RQ1 pairs involved were rerun; plots and tables use the newest run in each directory.
- `git_dirty: true` in the smoke runs' meta.json came from a regenerated plot (a tracked PNG), not code. The flag now covers only code, build, config and script paths (`git_dirty_any` keeps the old meaning).
- Rebuild-version latencies on the laptop rise after each 15-thread rebuild burst; rebuild is a recall reference (CLAUDE.md), not a latency competitor.
- `repair_seconds` in `results/delete10_sift100k/` was measured while the stray process was running; its recall and locate numbers are deterministic and unaffected.

## Deviations from the plan
- None to the versions, workloads, metrics or research questions.
- Inline uses the same router as background in RQ1 (CLAUDE.md); a second config matches the plan's "Wolverine-style" inline literally (ADR-004).

## Stretch goals (TODO, with a plan)
- **Text-fact replacement set.** Embed a small set of facts and their edited variants (e.g. 50K short statements from a public QA corpus, each with 1–3 paraphrased or value-changed edits) with an open sentence-embedding model, offline in Python, saved as `.fbin`. Feed it to the existing `replacement` trace generator by adding a "paired variants" mode that reads the variant vectors instead of adding Gaussian noise. Nothing in the C++ hot path changes.
- **10M runs.** SIFT10M (first 10M of SIFT1B, bvecs; ~1.3 GB range download) or DEEP10M (~3.8 GB, needs approval under rule 9). Memory at R=64: about 2.6 GB of adjacency plus 5.1 GB of float vectors (SIFT, 128-d). Per-round ground truth with the incremental method is O(changed rows × queries) per round plus occasional per-query recomputes; budget a one-time ~1 h ground-truth pass on the Linux machine. Add a `full_sift10m` profile; no code changes expected beyond capacity (uint32 ids hold up to 4.29B).
