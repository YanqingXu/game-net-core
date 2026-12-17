# HP0 Hot-Path Cost Ledger

`gamenet_hot_path_benchmark` is the HP0 opt-in benchmark suite. It does not add
another server implementation. `tools/run_hot_path_cost.py` drives the existing
Core, Phase 4, queued-runtime, and capacity executables and freezes their raw
semantic JSON in one `gamenet.hot_path_cost.v1` ledger.

The suite is available only when `GAMENET_BUILD_BENCHMARKS=ON`. It is not a
CTest, is not installed, and changes no public API.

## Preregistered matrix

`benchmarks/hot_path_cost_inventory.json` is reviewed input, not generated
output. It fixes the commands, baseline implementation label, primary metric,
guardrails, required cost fields, and HP slices that consume each baseline.

| Scenario | Current baseline | Main coverage |
| --- | --- | --- |
| `framing.callback-copy` | `PacketFramer::push()` callback/copy path | HP1 |
| `network-logic.callback-mutex` | callback + `GameCommandQueue` mutex | HP2/5/6/7 |
| `readiness-send.callback-borrowed` | epoll/IOCP + borrowed `trySend` | HP3/4/5/8 |
| `broadcast.current-owner-tasks` | current owner-grouped tasks | HP4/5/6 |
| `connection-capacity.current` | 10k current connection/storage path | HP3/6/8 |
| `overload-recovery.current` | current hierarchical budgets | HP4/5/6/8 |

Inventory changes invalidate comparison with an earlier ledger unless the
review explicitly treats the change as a new scenario version.

## Schema

Every sample has the same ordered cost keys:

```text
cycles, instructions, llc_load_misses, allocations, copied_bytes,
syscalls, wakeups, generic_posts, handoffs,
latency_p50_us, latency_p99_us, latency_p999_us, queue_age_max_us,
rss_bytes, overload_recovery_ms, shutdown_convergence_us
```

A measured zero is `0`. A counter not observed by the child benchmark or the
configured lab observer is `null` and has a non-empty entry in `unavailable`.
The runner never converts an unknown value into zero.

The current child paths already expose several exact costs, including queued
generic posts/handoffs, latency percentiles, maximum queue age, RSS, overload
recovery, and shutdown convergence. Platform counters, allocation counts,
copy counts, physical syscalls, and physical wakeups come from the fixed-lab
observer when the child does not expose them.

## Observer contract

The fixed lab passes `--observer-command PATH`. For each child sample the
runner invokes:

```text
PATH --cost-output OBSERVATION.json -- CHILD [arguments...]
```

The observer must preserve the child's stdout exactly, return the child's
failure as nonzero, and write one document:

```json
{
  "schema": "gamenet.hot_path_observation.v1",
  "costs": {
    "cycles": 1,
    "instructions": 1,
    "llc_load_misses": 0,
    "allocations": null,
    "copied_bytes": null,
    "syscalls": null,
    "wakeups": null,
    "generic_posts": null,
    "handoffs": null,
    "latency_p50_us": null,
    "latency_p99_us": null,
    "latency_p999_us": null,
    "queue_age_max_us": null,
    "rss_bytes": null,
    "overload_recovery_ms": null,
    "shutdown_convergence_us": null
  }
}
```

The example shows the shape only; a fixed-lab run is incomplete if any
scenario's preregistered `required_costs` remains `null`. Linux observers may
use `perf stat` plus allocation/copy probes. Windows observers may use the
reviewed PMC/ETW equivalent. Observer executable hashes are part of the ledger.

## Linux development observer (P0-1 and P0-2)

This opt-in executable implements seven costs for the six registered scenarios.
Use Linux LP64, GCC or Clang, a GNU-compatible linker with `--wrap`, static
project libraries, and Python 3.10 or newer. The lifetime test uses Linux
pidfds. The observer and fixtures are absent from ordinary builds and installs.
Start from a clean checkout. Use a fresh results directory outside the tree
or under ignored `out/`. The capacity case opens 10,000 loopback connections,
so allow enough descriptors for both endpoints in this shell.

```bash
cmake -S . -B out/hp0-linux -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DGAMENET_BUILD_TESTING=OFF -DGAMENET_BUILD_BENCHMARKS=ON \
  -DGAMENET_ENABLE_EXPERIMENTAL=OFF -DGAMENET_ENABLE_HP0_LINUX_OBSERVER=ON
cmake --build out/hp0-linux --target gamenet_hot_path_benchmark \
  gamenet_hp0_observer_fixtures --parallel 4
bin="$PWD/out/hp0-linux/benchmarks"
python3 tests/cmake/test_linux_hot_path_observer.py "$bin"
host=(--native-runner)
if grep -qi microsoft /proc/sys/kernel/osrelease; then host=(--wsl); fi
python3 -B tools/run_hot_path_cost.py \
  --core-executable "$bin/gamenet_core_benchmark" \
  --phase4-executable "$bin/gamenet_phase4_benchmark" \
  --capacity-executable "$bin/gamenet_capacity_profile" \
  --queued-executable "$bin/gamenet_multi_io_queued_benchmark" \
  --observer-command "$bin/gamenet_linux_hot_path_observer" \
  --output-root out/hp0-observed --platform linux --backend epoll \
  --build-type Release --commit-sha "$(git rev-parse HEAD)" --working-tree clean \
  --evidence-class development "${host[@]}" --runner-id local-development \
  --cpu-model "$(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2)" \
  --cpu-affinity "$(taskset -pc $$ | cut -d: -f2)" --frequency-policy unmanaged \
  --compiler "$(c++ --version | head -1)" --command-context hp0-linux --samples 10
python3 -B tools/validate_hot_path_cost.py --input out/hp0-observed/hot-path-cost.json
```

- The parent attaches three independent [perf events](https://man7.org/linux/man-pages/man2/perf_event_open.2.html)
  before releasing the child. They count user-mode CPU cycles, retired
  instructions and LLC read misses from exec to exit across inherited threads.
  Kernel and hypervisor execution are excluded. Unsupported events, denied
  access, short reads, zero running time and partial scheduling yield `null`.
  Counts are never scaled. The optional `unavailable` map in the observation
  carries a nonempty reason for each missing probe result. The ledger keeps
  those reasons unless a child supplies the cost itself. Validation checks
  them against the hashed observation. Earlier observers without this map
  remain supported.
- `allocations` counts successful calls to the eight scalar/array, aligned and
  nothrow C++ allocation entry points referenced by benchmark objects and
  linked static archives. It includes startup and shutdown through the probe's
  exit report. Direct C allocation, inlined calls and allocations internal to
  shared libraries are outside the count.
- `copied_bytes` sums byte lengths from external `memcpy` and `memmove`
  calls in the same linked objects across all threads. Each move contributes
  its requested length once, even if the ranges overlap. This excludes
  inline copies, shared-library internals, kernel transfers and `memset`.
  The two totals share one versioned pipe record. Rebuild all four children
  with this observer. Missing, malformed, old or duplicate reports leave both
  fields unavailable.
- `syscalls` counts [raw_syscalls/sys_enter](https://github.com/torvalds/linux/blob/master/include/trace/events/syscalls.h)
  events, including attempts that return errors. `wakeups` counts
  [sched/sched_waking](https://github.com/torvalds/linux/blob/master/include/trace/events/sched.h)
  events in the waking context of the measured tasks. Targets can be outside
  the benchmark. Incoming wakeups, context switches, eventfd writes and
  logical posts are different measurements. The observer records counts
  only. No syscall arguments, target identities or payloads are collected.
  Both events inherit across threads and cover exec through exit, including
  startup and report delivery. Tracefs must expose the event IDs and the
  host must allow perf access to kernel tracepoints. A failure affects only
  that event. Review each sample's `unavailable` map before interpreting it.
- Shared atomic increments and the reporting code have a measurement cost.
  Compare like-for-like instrumented builds only. Use a separate build with
  the observer disabled for uninstrumented timings. The synthetic perf reader
  is linked only into a contract fixture. Its private `--fixture-cost-output`
  option is incompatible with the runner. Supplying that fixture as
  `--observer-command` fails before the benchmark starts.

A development ledger can validate with unavailable counters. Verify hardware
support and permissions on the intended native runner. The current inventory
requires 57 observations per round. The children supply 21 and the observer
must supply the other 36 across seven counter types.

### Child costs added to the baseline

- For broadcast, `measurements.broadcast_scheduled_tasks` counts one accepted
  owner executor post per task in the current dispatcher. Phase 4 checks this
  total against grouping and batch size. The registered workload has 2,048
  posts over 32 iterations and 131,072 endpoint deliveries. Revisit this
  mapping if the dispatcher starts coalescing tasks.
- For overload recovery, `shutdown.convergence_us` is steady-clock time from
  the driver's graceful-stop request through reader joins, client socket
  release and observation of server completion. It excludes the later loop
  quit timer. HP0 requires `shutdown.drained=true`, zero forced connections,
  finite nonnegative time and the existing teardown checks. The recovery
  window is timed separately.

These two source mappings change the inventory hash. Start a new baseline
with both platforms. Historical ledgers need their original inventory and
cannot be compared across the change. Workload arguments, required costs,
primary metrics and guardrails are unchanged.

## Laboratory preflight

`tools/preflight_hot_path_cost.py` checks readiness before ten-sample collection.
It reads the actual executing OS, kernel identity and WSL indicators, and checks
the exact source commit and Git status itself. Supplying `--platform linux` or
`--native-runner` cannot turn WSL or a Windows process into native Linux evidence.
The ledger runner performs the same independent host checks.

An inspection without `--probe` starts no observer or benchmark. It writes
`preflight.json` with the missing resources and each scenario's costs that the
observer must supply. It exits nonzero and never reports readiness. For example:

```powershell
python tools/preflight_hot_path_cost.py `
  --platform windows --backend iocp `
  --output-root hot-path-results/preflight-inspection
```

Provide the reviewed observer, all four Release binaries, named runner and
frequency policy on a clean checkout, then add `--probe`:

```powershell
python tools/preflight_hot_path_cost.py `
  --platform windows --backend iocp --commit-sha (git rev-parse HEAD) `
  --runner-id $env:RUNNER_NAME --frequency-policy $env:HP0_FREQUENCY_POLICY `
  --observer-command $env:HP0_OBSERVER `
  --core-executable build-hot-path/benchmarks/Release/gamenet_core_benchmark.exe `
  --phase4-executable build-hot-path/benchmarks/Release/gamenet_phase4_benchmark.exe `
  --capacity-executable build-hot-path/benchmarks/Release/gamenet_capacity_profile.exe `
  --queued-executable build-hot-path/benchmarks/Release/gamenet_multi_io_queued_benchmark.exe `
  --output-root hot-path-results/preflight --probe
```

Linux uses `--platform linux --backend epoll` and the single-config executable
paths from the workflow. Each output directory must be new or empty. Probes
first execute two fresh nonce-bearing children through the actual observer:
one succeeds and one exits nonzero. The observer must preserve stdout byte for
byte, emit a valid observation for success, and propagate failure. Preflight
then runs one real child per scenario with the unchanged inventory arguments,
checks the returned parameters against every preregistered argument, reuses the
existing child semantic validators, and checks merged required costs.
A declarations-only observer, missing counter, conflicting child/observer value,
changed executable, or failed lifecycle check stops preparation immediately.
Malformed observations, duplicate JSON keys, non-finite or oversized numeric
values are rejected with a structured failure rather than accepted as costs.
The 10k connection scenario remains 10k during this check; no shortened load can
pass it. No probe starts while basic prerequisites are missing.

Provision enough loopback client ports for 10,000 simultaneous connections
plus listener, other applications and connection turnover. On Windows inspect
`netsh int ipv4 show dynamicport tcp` and
`netsh int ipv4 show excludedportrange protocol=tcp`. The workflow records
both in `machine.txt`. A failed warmup leaves diagnostic sidecars only.

The manual workflow runs this gate before collecting the ledger. The ledger's
own first warmup also rejects missing required costs immediately, so invoking
the runner directly cannot postpone that failure until all ten rounds finish.
Preflight retains its handshake/raw artifacts separately, always sets
`promotion_eligible=false`, and never supplies ledger warmups or recorded
samples. A ready result permits collection; it does not close HP0.

This check exercises the observer rather than accepting a capabilities file.
It does not certify the correctness of an arbitrary observer's instrumentation:
the executable and its allocation/copy/PMC/ETW collection method still need lab
review. The observed host is the process's OS, not proof of a particular physical
machine or an enforced frequency policy. Runner provisioning must separately
pin affinity, establish the reviewed policy, and register online self-hosted
Linux and Windows `x64,gamenet-performance` runners. An observer that only
supplies cycles/instructions/cache misses cannot complete HP0: framing also
requires allocation and copied-byte observations; other scenarios require
syscalls, physical wakeups and costs absent from their child JSON.

Behavioral tests in `tests/cmake/test_hot_path_preflight.py` execute observer
test doubles solely to test forwarding and fail-closed behavior. Their output
is never performance or fixed-lab evidence. The existing HP0 repository contract
runs these tests on its normal CI path.

## Development run

The separate `hp0-linux-diagnostics.yml` workflow checks the actual hosted
Ubuntu runner's available PMUs and tracepoint access. It uses the real
observer and saves `host.txt`, the development ledger, and `coverage.json`.
It makes no system policy changes. Replay either platform's development
ledger with `python tools/summarize_hot_path_development.py --input PATH
--commit-sha SHA --output coverage.json` from the matching checkout. Each
required cost has an observed sample count and missing counts by reason.
The report includes measured zeros. A hosted run cannot satisfy the fixed lab.

### Provisioning results from December 2026

The [ordinary Ubuntu run](https://github.com/YanqingXu/game-net-core/actions/runs/49995244931)
and native Windows development ledger used clean checkout `e7ac999`. Each
completed all 60 recorded samples. On Windows the original dynamic range
55536–65535 included 500 excluded ports. A temporary active range of
49152–65535 allowed all 10,000 clients in the warmup and every recorded
iteration. All stops drained with zero forced connections. Both active and
persistent settings were verified at their original values afterward. Check
the actual free capacity on each lab host before scheduling the run.

Ubuntu observed 320 of 570 required costs as an ordinary user. A separate
[one-time diagnostic](https://github.com/YanqingXu/game-net-core/actions/runs/49996312984)
at `9297f42` used two event IDs read from that runner's tracefs and a temporary
PERFMON capability on the observer. The child had no effective, permitted or
ambient capabilities. The job recorded removal of the observer capability.
It observed all 50 required syscall and 20 wakeup values, reaching 390/570.
The three hardware events each failed in all 60 samples with
`perf_event_open` errno 2. The guest listed no CPU PMU event source.

For the fixed lab, verify real user-mode cycles, instructions and LLC read
misses on the intended CPU set. Check the two tracefs ID files and inherited
perf events as the actual runner service user. The standard observer reads
the local kernel IDs directly. The one-time job's IDs and temporary access
are specific to that run. Never reuse IDs on another host or combine its
partial counters with another revision's ledger. The retained manual
development workflow does not elevate privileges.

Development evidence is useful for checking commands and schema but cannot
promote a fast path. On Windows with a multi-config generator:

```powershell
cmake -S . -B build-hot-path `
  -DGAMENET_BUILD_TESTING=OFF `
  -DGAMENET_BUILD_BENCHMARKS=ON `
  -DGAMENET_ENABLE_EXPERIMENTAL=OFF
cmake --build build-hot-path --config Release `
  --target gamenet_hot_path_benchmark --parallel

$sha = git rev-parse HEAD
python tools/run_hot_path_cost.py `
  --core-executable build-hot-path/benchmarks/Release/gamenet_core_benchmark.exe `
  --phase4-executable build-hot-path/benchmarks/Release/gamenet_phase4_benchmark.exe `
  --capacity-executable build-hot-path/benchmarks/Release/gamenet_capacity_profile.exe `
  --queued-executable build-hot-path/benchmarks/Release/gamenet_multi_io_queued_benchmark.exe `
  --output-root hot-path-results `
  --platform windows --backend iocp --build-type Release `
  --commit-sha $sha --working-tree dirty --evidence-class development `
  --native-runner --runner-id local-development `
  --cpu-model local --cpu-affinity inherited `
  --frequency-policy unmanaged --compiler msvc `
  --command-context local-smoke --samples 1

python tools/validate_hot_path_cost.py `
  --input hot-path-results/hot-path-cost.json
```

Use `--wsl` for WSL. WSL and dirty-worktree ledgers remain development-only.
The runner independently checks `git rev-parse HEAD` and full porcelain status
under `--source-root` (the current directory by default), so `--commit-sha` and
`--working-tree` are assertions rather than trusted metadata.

Every child invocation also retains its actual argv and byte-for-byte stdout
and stderr in `.command.json`, `.stdout.bin`, and `.stderr.bin` sidecars beside
its observation path. Each scenario has a separate `warmup.observation.*` set;
recorded samples use `sample-NN.observation.*`. Nonzero exits, malformed JSON,
invalid UTF-8, and timed-out partial output remain available for diagnosis.
These sidecars are diagnostic artifacts outside the ledger's indexed hashes;
the existing manifest-indexed sample JSON and observation files remain the
authority for validation and promotion. Retained warmups do not count as samples.

## Fixed laboratory gate

The optional manual input `linux_child_probes` defaults to false. Enable it
only with a reviewed observer that reads the matching allocation/copy pipe
report. This instruments the four child binaries. The external observer path
and the real preflight are still required. Use identical settings for paired
measurements on the same runner.

`.github/workflows/hot-path-benchmark.yml` is manual-only and targets named
self-hosted Linux and Windows performance runners. The runner service is pinned
to the reviewed CPU set, so every child inherits the recorded affinity. The
workflow requires a clean checkout, native epoll/IOCP execution, Release,
exactly one unrecorded warmup, at least ten scenario-round-robin samples, and a
lab observer. It validates with `--require-fixed-lab` and retains all raw JSON,
stderr, observation files, manifest, toolchain, and machine information.

Hosted CI runs the repository and workflow contracts only; a hosted runner is
not stable enough to mint performance promotion evidence. A complete Linux
ledger and complete Windows ledger must be indexed against the same exact
commit before HP0 closes. Until that happens, HP1-HP8 promotion, integration,
default-path changes, and installed API additions remain blocked by evidence.

After both jobs succeed, the hosted index job downloads their exact artifacts.
It runs `tools/index_hot_path_pair.py` against the checkout inventory and
revalidates all samples with the fixed-lab validator. It checks the commit,
platform, workflow run and attempt, then matches each ready preflight to the
runner, frequency policy, observer and executable hashes in its ledger.
Rerun both jobs together. A single-job retry cannot reuse a previous attempt.
The `hot-path-pair.json` artifact records the inventory, preflight and manifest
hashes. Archive it with both full artifacts and enter the reviewed pair in the
[commit-bound evidence ledger](commit_bound_evidence_ledger.md) before closing
HP0. The hosted job never runs a benchmark or grants promotion.

## Experimental prestudy while HP0 is open

HP0 evidence collection may run in parallel with at most one HP1-HP8 runtime
prototype labeled `EXPERIMENTAL-PRESTUDY`. The prototype must be default-off,
non-installed, non-exported, absent from the production Core path and public
manifests, and unable to replace any preregistered current-path baseline.
Design, contracts, and benchmark scaffolding may be prepared out of milestone
order, but a runtime experiment must use real satisfied dependencies and retain
deterministic owner, admission, failure, shutdown, and zero-residue tests.

Prestudy results are development-only. They may support
`KEEP-EXPERIMENTAL`, `REJECT`, or `DEFER`, but cannot produce `INTEGRATE`, a
5%/3% promotion decision, a default switch, an installed API, or a release.
After HP0 closes, a surviving candidate must enter its formal HP slice and be
remeasured against the fixed exact-commit baseline.

## Interpretation

The ledger is a cost baseline, not a threshold by itself. Candidate promotion
uses the preregistered primary metric, a 95% bootstrap confidence interval, the
5% minimum improvement rule, and the 3% non-target guardrails from `plan.md`.
Correctness, ownership, generation, backpressure, recovery, and zero-residue
contracts remain mandatory even when the performance comparison improves.
