# Findings so far

These are from two laptops, so treat them as development results. The 100-round Linux runs have not been done. Full tables are in the README, raw data in `results/`.

## Background repair does not lower search tail latency here

SIFT1M, 30 rounds, every version held to 800 updates per second (`rq1_main_eqrate`):

| | P99.9 search | P99 delete | Mean recall |
|---|---|---|---|
| inline | 332 µs | 6049 µs | 0.9868 |
| background, 4 workers | 348 µs | 12.5 µs | 0.9868 |
| inline, same thread count | 298 µs | 6067 µs | 0.9868 |

The project set out to show that inline repair causes search spikes and background repair removes them. On this machine inline repair does not cause spikes, so there was nothing to remove. What background repair does improve is the update side: deletes return in microseconds instead of milliseconds.

An earlier batch showed a larger gap against background (386 µs to 242 µs). Most of that came from an unfair comparison: at 2,000 requested updates per second, inline only managed about 880, so background was doing over twice the work. Fixing the rate is why the table above exists (ADR-017).

## Letting repairs pile up costs little recall

With 0.5%, 2% and 8% of the index waiting for repair, mean recall on SIFT1M was 0.9865, 0.9861 and 0.9863, against 0.9868 when everything is repaired. Never repairing drops it to 0.9734.

At 2% and 8% the four workers did not fully catch up between batches, so the real backlog was larger than the setting.

## Other results (SIFT100K)

- One worker cannot keep up at four times the update rate. Two nearly do, and four clear it.
- With the default risk threshold the router picks the careful fix for only about 2% of deletes, so it behaves almost like the cheap fix alone.
- CONDA's default search width misses about a third of a deleted node's in-neighbors at R = 64. Raising it from 128 to 512 cuts that to 13%.

## Open questions

- Short stalls of 10 to 35 ms hit all threads at once in some runs. Removing them barely changes P99.9, and the cause is unknown.
- A few live nodes become unreachable during updates, in every repaired version. None are unreachable right after the build.
- The laptop runs leave cores idle. A fully loaded machine is where background repair should matter most.

## Measurement notes

- The first set of runs was thrown out because a stuck process held one core throughout, and timer slack was being counted as latency (ADR-014).
- Each run now records the load average and any process using more than half a core.
- The laptops mix fast and slow cores and do not allow pinning threads, so tail numbers are noisy.
