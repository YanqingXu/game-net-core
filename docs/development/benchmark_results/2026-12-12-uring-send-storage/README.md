# Hub Send storage on Linux

The idle, single-operation path saves one payload allocation and one copy.
The measured CPU benefit depends on workload. A queued segment still needs
a Hub copy until it can be submitted. TCP settings, native flags, public
headers and ownership boundaries are unchanged.

## Reproducing storage counts

Use Linux LP64, a compiler using the Itanium C++ ABI and a linker with GNU
`--wrap` support. The opt-in probe has its own executable and is excluded
from the default build, CTest and installation.

```bash
cmake -S . -B build-send -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DGAMENET_ENABLE_EXPERIMENTAL=ON -DGAMENET_BUILD_BENCHMARKS=ON
cmake --build build-send --target gamenet_io_uring_send_storage_probe \
  gamenet_io_uring_shared_tcp_hub_benchmark
build-send/benchmarks/gamenet_io_uring_send_storage_probe > build-send/counts.csv
```

For a baseline without the probe target, build the same static libraries at
`7e6bc57` and link the current probe against them. Run from the current tree
with `base` set to the baseline build directory.

```bash
g++ -std=c++23 -O3 -DNDEBUG -DGAMENET_EXPERIMENTAL_IO_URING=1 -Iinclude -Isrc \
  benchmarks/io_uring/send_storage_probe.cpp \
  "$base/src/experimental/io_uring/libgamenet_experimental_io_uring.a" \
  "$base/src/core/libgamenet_core.a" -pthread \
  -Wl,--wrap=_Znwm,--wrap=memcpy,--wrap=memmove,--wrap=memset \
  -o build-send/baseline-probe
build-send/baseline-probe > build-send/baseline.csv
```

The owner thread counts external calls to scalar operator new, memcpy,
memmove and memset. Inlined operations, shared library internals and kernel
copies are outside the counters. The probe overwrites the source after
admission, checks FIFO bytes through EOF, and verifies shutdown accounting.
Each build gave identical CSV output across three runs.

| Measured interval | Counter | [Baseline](baseline.csv) | [Candidate](candidate.csv) |
| --- | --- | ---: | ---: |
| First 64 B on an idle connection | allocations / bytes copied | 2 / 128 | 1 / 64 |
| First 4 KiB on an idle connection | allocations / bytes copied | 2 / 8192 | 1 / 4096 |
| Next seven queued 4 KiB frames together | allocations / bytes copied | 7 / 28672 | 7 / 28672 |
| Dispatch of a 32 KiB frame in eight 4 KiB submissions | bytes moved with memmove | 114688 | 0 |
| 4 KiB Engine Send rejected by the byte budget | allocations / bytes copied | 1 / 4096 | 0 / 0 |

`first` and `queued` cover synchronous Hub calls. `dispatch` includes loop
overhead through the last progress callback. `rejected` covers a separate
Engine call after filling its byte budget.

## Paired measurements

Ubuntu 24.04 on WSL2 Linux 6.18.58.1, GCC 13.3, Release, CPUs 4 and 6.
Baseline `7e6bc57` and candidate `3aeb86c` used identical installed headers.
Timings used separate executables without the allocation wrappers. Each
workload discarded one warm-up pair and alternated baseline-first and
candidate-first runs. The changes are medians of pairwise percentage changes.
The 95% intervals resample pairs 10,000 times with replacement using Python
`random.Random(20261201)` per metric, taking sorted positions 250 and 9750.

| Workload and metric | Baseline median | Candidate median | Paired change | 95% interval |
| --- | ---: | ---: | ---: | ---: |
| Shared Hub 64 B, process ns/RTT | 5994 | 5978 | −0.25% | −1.44% to +0.52% |
| Shared Hub 64 B, RTT/s | 342232 | 343622 | +0.24% | −0.49% to +0.86% |
| Shared Hub 4 KiB, process ns/RTT | 7800 | 7372 | −5.54% | −6.75% to −5.02% |
| Shared Hub 4 KiB, RTT/s | 255884 | 271227 | +5.85% | +4.80% to +7.21% |
| Churn 64 B, owner ns/echo | 3652.50 | 3647.03 | −1.83% | −2.63% to −1.00% |
| Churn 64 B, P99 µs | 860.5 | 845.0 | −1.90% | −7.73% to +4.77% |
| Churn 64 B, P99.9 µs | 1141.5 | 1172.5 | +1.54% | −8.93% to +10.49% |
| Churn 64 B, slowest retirement µs | 513.82 | 579.13 | +12.38% | −1.91% to +19.68% |
| Churn 64 B, slowest capacity recovery ms | 3.83 | 3.84 | −0.40% | −2.94% to +1.29% |

[Shared Hub samples](shared.csv) use 16 pairs per payload. Each run performs
256 × 500 round trips. Process CPU is the child user plus system CPU delta
over the whole process divided by completed round trips. It includes the
echo peer. Run each payload against both builds and validate every JSON file.

```bash
for bytes in 64 4096; do
  out="build-send/shared-$bytes.json"
  taskset -c 4,6 build-send/benchmarks/gamenet_io_uring_shared_tcp_hub_benchmark \
    256 500 "$bytes" > "$out"
  python3 tools/validate_io_uring_shared_hub_benchmark.py --require-release "$out"
done
```

The [first churn run](churn.csv) and [reverse-order repeat](churn-reverse.csv)
each have 12 pairs after warm-up. The table pools 24 pairs. Both use the
installed-package observer from `6505e753a135f5141122f3b30851fd6a7e3c8303`.
Build
`benchmarks/io_uring/installed_acceptance/churn` against each Release prefix
with `GAMENET_CHURN_SCHEDULER=ON`. Run `taskset -c 4,6 hub_churn io_uring`
in separate directories, capturing stdout in `metrics.json`. Validate the
metrics and RTT file with `hub_scheduler.analyze(path, "control")`.
All runs completed 128,000 echoes across 256 routes and four replacement
waves, with all four expected capacity rejections and clean retirement.

The 64 B steady workload and latency intervals include zero. The slowest
retirement wave took longer in 16 of 24 pairs. Its paired median change was
+12.38% in the first run and +11.41% in the repeat. The pooled interval
still includes zero. Recheck retirement on native Linux before promotion.
These local results leave the HP0 promotion decision unchanged.
