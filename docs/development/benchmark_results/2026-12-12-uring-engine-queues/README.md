# Bounded io_uring Engine queues on Linux

## Lifecycle contract

The EventLoop owner constructs one queue for unsubmitted target and cancel
identities and one for completed notices. The former holds the actual native
SQ size. The latter holds `maxOperations` notices. A target retains its slot
through notice transfer. Queue storage cannot grow after construction.
With the default limits on x86-64 Linux and GCC 13.3, the two element arrays
occupy 64 × 8 + 64 × 80 = 5,632 bytes per Engine. This is their total storage,
excluding container and allocator overhead. Payloads still have a separate
byte budget. Larger operation limits increase startup memory proportionally.

The [Engine contract](../../../../tests/contract/io_engine/test_io_uring_completion_engine.cpp)
fails successive construction allocations and checks descriptor reuse.
Three independent probes inject allocation failures during target submission,
cancel submission and completion delivery. Each failed on `cb6600a` and passed
on `60cfb51` in WSL2. Each probe reuses a single operation slot for 128 rounds.
The positive control fails Send payload allocation before admission.

A separate case requests three SQ entries, fills the four returned by Linux
across a wrap and drains five Accepts and their five cancellations with a
completion budget of two. This burst can exceed the eight mapped CQ entries.
Shutdown timed out on the baseline. The candidate refills the mapped CQ on
the kernel overflow signal and retains all five notices until taken.
The [submission fault contract](../../../../tests/contract/io_engine/test_io_uring_zero_progress_probe.cpp)
covers a submitted prefix followed by a failed suffix, interruptions, zero
progress and cancel errors. Both contracts passed 50 consecutive Release
runs each in WSL2.

## Native Linux comparison

[Run 48992653384](https://github.com/YanqingXu/game-net-core/actions/runs/48992653384)
used two Ubuntu 24.04 jobs with installed Release packages. Source revisions
are [baseline](https://github.com/YanqingXu/game-net-core/commit/cb6600a251f503b1c8e0dfa94cfc02ef6eaf6af2)
and [candidate](https://github.com/YanqingXu/game-net-core/commit/60cfb51bad4054fc9eec4143dadf9e6bf32c34b6).
The [driver](https://github.com/YanqingXu/game-net-core/tree/40c9628458ef03e4f089815e08ca5bb4a4f5c022/benchmarks/io_uring)
pins both revisions and the [churn observer](https://github.com/YanqingXu/game-net-core/tree/6505e753a135f5141122f3b30851fd6a7e3c8303/benchmarks/io_uring/installed_acceptance).
Each job checked all 12 experimental contracts per build and compared installed
headers and Core archives byte for byte.

[Baseline counts](baseline.csv) and [candidate counts](candidate.csv)
come from the separate [Send storage probe](../2026-12-12-uring-send-storage/README.md).
The eight-completion dispatch intervals each saved one allocation and 480
requested bytes. The probe includes payload and loop work. The isolated
fault probes above check queue storage directly.

Each job ran one warm-up pair and 24 measured pairs per workload. Execution
order alternated within each job and reversed across jobs. Each trial used
256 connections and 128,000 round trips or echoes. Steady-state CPU covers
the whole process including the peer. Churn CPU covers the owner thread.
[Paired estimates](paired.csv) report the median of percentage changes
within pairs. The 95% intervals use 10,000 bootstrap draws of whole pairs
with seed 20261201, taking sorted draws 250 and 9750 (one-based).

The [steady](steady.csv) and [churn](churn.csv) trial rows retain execution
order and warm-ups (pair 0). In the steady table, `kind` is payload bytes.
Repeat 1 used an AMD EPYC 7763, repeat 2 an AMD EPYC 9V45. Both used Linux
7.0.0-1020-azure, GCC 13.3 and CPUs 0 and 2 on separate cores. Results below
pool 48 measured pairs per workload. The two machines differ in speed, so
the change between unpaired column medians can have a different sign from
the median within-pair change.

| Workload | Metric | Baseline median | Candidate median | Paired change | 95% interval |
| --- | --- | ---: | ---: | ---: | ---: |
| 64 B steady | Process ns/RTT | 19373.95 | 19641.79 | +0.10% | -0.33% to +0.49% |
| 64 B steady | RTT/s | 105832.48 | 103972.39 | -0.09% | -0.50% to +0.33% |
| 64 B steady | P99 µs | 2912.50 | 2913.50 | -0.34% | -1.56% to +1.59% |
| 64 B steady | P99.9 µs | 3351.50 | 3305.00 | -1.86% | -4.67% to +1.95% |
| 4 KiB steady | Process ns/RTT | 21755.23 | 21773.38 | -0.83% | -1.09% to -0.61% |
| 4 KiB steady | RTT/s | 94047.59 | 93684.62 | +0.85% | +0.63% to +1.11% |
| 4 KiB steady | P99 µs | 3299.00 | 3245.00 | -2.70% | -4.41% to +0.85% |
| 4 KiB steady | P99.9 µs | 3856.00 | 3770.00 | -1.43% | -4.01% to +3.13% |
| 64 B churn | Owner ns/echo | 11812.10 | 11684.38 | -0.37% | -0.51% to -0.18% |
| 64 B churn | P99 µs | 1870.50 | 1868.00 | -0.33% | -0.84% to +0.03% |
| 64 B churn | P99.9 µs | 2275.50 | 2104.50 | -2.31% | -13.53% to +1.98% |
| 64 B churn | Slowest retirement µs | 1420.72 | 1418.96 | +0.10% | -1.10% to +0.83% |
| 64 B churn | Slowest recovery ms | 5.31 | 5.38 | -0.01% | -0.42% to +0.16% |

The clearest effect is predictable queue storage. The 4 KiB CPU change was
-1.03% on repeat 1 and -0.18% on repeat 2. The second interval includes
zero. The pooled 64 B steady CPU, latency, retirement and recovery intervals
also include zero. These measurements support retaining the experimental
default of OFF and leave production backend selection unchanged.

## Evidence checks

The driver validated all 150 trials on each runner. Local replay verified
each archive against its SHA-256, checked each 550-file manifest and rebuilt
the summaries from the raw records. The two jobs produced identical
allocation counts for each revision. An independent pass checked group
sizes, both arm medians and paired changes for all 115 estimates.

| Repeat | Archive SHA-256 |
| --- | --- |
| 1 | `1cad1c86a683e42f3d5a4cc8d09482da4b116b3e3e724fcf1f903472d86c8258` |
| 2 | `2520b6749f83314e3f5fa1e7ad9929f08e39dc396c1262bb248df2ea187c5a68` |

While the Actions artifacts are available, extract each into `repeat-1`
or `repeat-2` and check out the linked driver and observer into `driver`
and `observer`. From their parent directory run the following on Linux.

```bash
for i in 1 2; do
  python3 -B driver/benchmarks/io_uring/verify_queue_native.py --verify \
    --driver 40c9628458ef03e4f089815e08ca5bb4a4f5c022 \
    --observer observer --repeat "$i" --root "repeat-$i"
done
python3 -B driver/benchmarks/io_uring/summarize_queue_native.py \
  repeat-1/summary.json repeat-2/summary.json > paired.csv
```
