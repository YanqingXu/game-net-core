---
status: active
target: gamenet_hot_path_benchmark
migration_source: native
promote_gate: none
artifact_kind: benchmark
migration_mode: redesign
source_commit: 202bf9f993575d144c4c440a3972dd80733da0a7
source_paths: benchmarks/core/main.cpp;benchmarks/phase4/main.cpp;benchmarks/capacity/main.cpp;benchmarks/runtime_profiles/multi_io_queued.cpp
---

# Use-Case Intent: HP0 Hot-Path Cost Baseline

## Intent

HP0 creates a reproducible cost ledger before any HP1-HP8 data-path promotion
or default-path change. A bounded experimental-prestudy exception may explore
isolated alternatives while HP0 evidence is pending, but cannot replace the
baseline or advance a milestone.
The opt-in suite reuses the current callback and mutex-backed implementations,
keeps each child benchmark's semantic validator as the correctness authority,
and records comparable structural and latency costs in
`gamenet.hot_path_cost.v1`. It changes no installed target or runtime behavior.

## Scenario Contract

The preregistered inventory covers:

- `framing.callback-copy`: current `PacketFramer::push()` framing;
- `network-logic.callback-mutex`: real NetworkLoop to LogicShard command and
  owner-return flow using the current `GameCommandQueue` path;
- `readiness-send.callback-borrowed`: real TCP ping-pong through epoll on
  Linux and IOCP on Windows, covering readiness/completion dispatch and send;
- `broadcast.current-owner-tasks`: real owner-grouped broadcast fanout;
- `connection-capacity.current`: 10k real TCP connection establishment,
  idle-memory observation, close convergence, and server shutdown;
- `overload-recovery.current`: real slow-reader broadcast pressure and stable
  recovery with exact terminal and zero-residue checks.

Every scenario preregisters one primary metric, guardrail metrics, exact
arguments, and the HP slice for which it is a baseline. Inventory drift is an
intent change and cannot occur inside a performance comparison.

## Output Contract

- The suite manifest is exactly `gamenet.hot_path_cost.v1` and preserves every
  raw child JSON file plus SHA-256.
- The fixed cost-key set is: cycles, instructions, LLC load misses,
  allocations, copied bytes, syscalls, wakeups, generic posts, cross-domain
  handoffs, P50/P99/P999, maximum queue age, RSS, overload recovery, and
  shutdown convergence.
- A counter that the current child or platform cannot observe is `null` and
  has a non-empty unavailable reason. Zero means an observed exact zero.
- One unrecorded warmup precedes at least ten recorded samples per scenario.
  Sampling is round-robin by scenario so temperature and temporal drift are
  visible; raw parameters must remain identical across samples.
- The manifest records the clean exact commit, working-tree state, platform,
  backend, native/WSL classification, runner id, CPU model, affinity, frequency
  policy, compiler, build type, command, executable paths and hashes.
- The runner independently reads `git rev-parse HEAD` and porcelain worktree
  status from `--source-root`; caller-provided identity cannot override either.
- `development` evidence may be dirty, WSL, or omit hardware counters, but is
  never promotion eligible. `fixed-lab` evidence fails closed on any such
  limitation or on a missing required cost.

## Child observations and evidence pairing

The next baseline inventory adds two child sources without changing workload,
primary metrics, guardrails or required costs. Its hash starts a fresh baseline.
Do not compare across the inventory change.

- Broadcast generic posts are the measured Phase 4 scheduled task total.
  Each such task is one accepted owner executor post in this implementation.
  Endpoint count, task high water and OS wakeups cannot supply this value.
- For slow broadcast recovery the driver times shutdown on its steady clock,
  starting immediately before stopGracefully and ending after joining readers,
  releasing client sockets and observing the ready server future. Only a
  Drained result with no forced connections qualifies. Exclude the subsequent
  owner-loop quit delay. A missing or invalid child value cannot be filled
  by an observer. Existing teardown and recovery checks remain mandatory.
- Pair only independently revalidated fixed-lab ledgers from the same workflow
  attempt, exact checkout and inventory. Index the two manifest hashes without
  comparing scores across platforms. An index is input to promotion review.

## Linux development observer

Only an explicitly instrumented benchmark build may count successful C++
allocation calls from its executables and static objects. Count throwing,
nothrow, array and aligned forms across threads. Shared-library internals,
inlined calls and direct C allocation are outside this metric. An uninstrumented
child has no allocation observation. A normal exit reporting zero is distinct.
The same opt-in objects count bytes requested from external memcpy and
memmove calls across threads, including overlapping moves. Kernel copies,
inlined operations and shared-library internals are outside this count.
Both totals travel in one versioned report. An incomplete, duplicate or
incompatible report supplies neither value.

System calls count raw_syscalls/sys_enter events in the observed tasks.
Wakeups count sched/sched_waking events in the waking context of those
tasks. This measures wake activity initiated in that context, including
targets outside the benchmark. It is independent of the generic post count
and does not count incoming wakeups or context switches. Use the kernel
event IDs on the executing host. Missing IDs and unavailable counters
leave each affected value null without dropping independent observations.

The observer owns its child, event descriptors and allocation pipe until
reap. It measures user-mode cycles, instructions and LLC read misses from exec
through exit, including inherited thread activity. Each event must have run
for its full enabled interval. Unavailable or partial observations carry a
reason alongside a null cost. The runner preserves that reason for missing
costs and the validator checks it against the original observation. Forward
child output unchanged and propagate failure. Instrumentation is absent from
ordinary builds, installed components and runtime APIs.

The separately linked synthetic perf reader is for contracts only. It must
reject the runner's `--cost-output` invocation before executing a child or
creating an observation. Only the real observer accepts that interface.

## Threading And Ownership

- The Python suite process owns configuration, child processes, raw files, and
  the final manifest; it mutates no EventLoop or connection state.
- Each child executable retains the owner/threading rules from its active
  benchmark intent. The suite waits synchronously for child termination and
  never injects a callback into a child EventLoop.
- There is no cross-thread shared mutable state in the suite. Child stdout is
  decoded as strict UTF-8; diagnostic stderr is retained with byte escapes.

## Lifecycle And Failure

- A nonzero child exit, invalid JSON, semantic mismatch, parameter drift,
  missing raw file, hash mismatch, or incomplete scenario aborts the suite.
- The output directory must be new or empty, so stale samples cannot satisfy a
  later run.
- An interrupted run may leave raw development artifacts but cannot produce a
  successful manifest.
- Fixed-lab evidence requires all child lifecycle checks to pass, including
  accepted-work accounting, overload recovery, close convergence, graceful
  stop, and zero retained fixed storage where the child schema exposes it.

## Development host diagnostics

The separate hosted Ubuntu diagnostic runs the original six workloads with
the real observer, records kernel counter availability and revalidates the
ledger. It cannot request fixed-lab status. Summaries count required values
per scenario and preserve missing reasons, including partial coverage.
Windows validation must keep all 10,000 simultaneous clients. Any temporary
host provisioning stays outside the benchmark and its child processes.

## Fixed Laboratory Boundary

- Linux evidence runs natively on the epoll runner; Windows evidence runs
  natively on the IOCP runner. WSL is development-only.
- The manual workflow targets named self-hosted performance runners. Hosted CI
  runs guards and isolated contract fixtures and cannot mint promotion evidence.
- CPU affinity and frequency policy are explicit non-empty reviewed strings;
  the runner configuration is an evidence input, not an inferred default.
- Recorded baselines use Release binaries from the same exact clean commit.
  HP1 promotion and integration cannot start until both platform ledgers
  validate and are indexed in the exact-commit evidence ledger.

## Experimental Prestudy Exception

- HP0 remains the unique performance-promotion and integration front while its
  fixed-lab evidence is incomplete.
- At most one HP1-HP8 implementation prototype may carry the
  `EXPERIMENTAL-PRESTUDY` label at a time, in parallel with HP0 laboratory
  evidence. The label is not a milestone status.
- A prototype is default-off, non-installed, non-exported, absent from public
  manifests and release assets, and not linked into the default production
  Core data path. It cannot change the production epoll/IOCP choice or current
  callback-and-mutex baseline.
- Design, intent, rules, contracts, and benchmark scaffolding may be prepared
  out of milestone order. Runtime prototypes must declare and satisfy their
  real technical prerequisites; mocks cannot prove a downstream composed
  optimization.
- Before implementation, each runtime prototype names its owner, ownership and
  release path, callback re-entry behavior, cross-thread marshal, bounded
  admission, shutdown settlement, and exact regression test file.
- All prestudy measurements are development evidence. Before HP0 closes they
  may conclude only `KEEP-EXPERIMENTAL`, `REJECT`, or `DEFER`; they cannot
  produce `INTEGRATE`, switch a default path, add an installed API, or satisfy
  a 5%/3% promotion gate.
- After HP0 closes, any surviving candidate re-enters its formal HP slice,
  reruns against the fixed baseline, and earns verification from scratch.

## Verification

- `tests/cmake/test_hot_path_benchmark_contract.py` verifies the active intent,
  default-off/non-installed target, inventory coverage, frozen schema keys,
  runner and validator fail-closed rules, and documentation.
- `tests/ci/test_hot_path_benchmark_workflow.py` verifies the manual-only named
  self-hosted Linux/Windows jobs, Release commands, ten samples, validation,
  immutable artifact retention and the downstream index job.
- `tests/cmake/test_hot_path_preflight.py` covers child source mappings,
  shutdown evidence and rejection of mismatched pairs by
  `tools/index_hot_path_pair.py`.
- `tools/validate_hot_path_cost.py` independently validates the manifest,
  inventory, raw files, hashes, platform identity, sample counts, parameter
  stability, cost availability, and child semantic invariants.

- `tests/cmake/test_linux_hot_path_observer.py` checks the Linux observer
  contract, including unsuccessful children, unavailable counters and rejection
  of synthetic observations on the runner interface.

## Non-Goals

- HP0 does not implement `PacketView`, mailbox/outbox, slot-arena epoll,
  segmented sends, credit leases, pools, coroutines, or io_uring promotion.
- HP0 does not add a public runtime factory, backend selector, mailbox, or
  installed benchmark component.
- A single echo peak or hosted-CI number is not production capacity evidence.
