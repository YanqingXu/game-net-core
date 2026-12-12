# Owner-local block reuse under scheduled Profile B load

This is an isolated follow-up to the owner batching experiment. No changes
to Core, the registered benchmark, installed targets or HP0 eligibility.

## Contract

One process-wide budget admits at most 64 simultaneous blocks for the
experiment. Reserve the entire block before allocation, including timestamps.
Only the I/O owner of a generation may append or discard its bytes. Logic
publishes successful FIFO posts. No frame waits for unpublished work. Allocate
only to join an already admitted successor. The original on-demand control immediately frees every block.
Preserve the 64-frame, 32 KiB bounds and the real endpoint's admission policy.

On quota or allocation failure, send a previously unsubmitted frame directly.
Never retry an endpoint refusal. A flush detaches its lease before a synchronous
send that may re-enter disconnect. Its span and bytes stay valid through the
call, including unwinding. Flush and discard both return the lease. Stale
callbacks, close and stop retain the previous generation and owner checks.
Require zero pending frames per route and no leases after both stop futures.

The two cache arms retain at most one or two blocks per I/O worker. Only
the process-wide budget is eligible. Idle, borrowed and detached blocks all
stay charged until deletion. Reserve at most half the global quota for
cache positions across threads. Additional returns go directly to delete.
A worker owns its slots until thread exit. It reports local hits, drains
the slots without recaching and returns its positions. No cache can retain
a pointer to a route, endpoint, callback, loop or short-lived test budget.
Reset both lengths before reuse and expose only newly populated ranges.

Run test_cache.cpp for cross-route reuse, re-entrant disconnect, exception
unwind, full-budget fallback, allocation failure, tight global limits,
idle retention before exit and zero charges after joining two workers.
Check zero live blocks immediately when both real stop futures are ready.
Before measuring, run test_storage.cpp for re-entry, allocation failure,
overload, exceptions, quota contention and 10,000 idle batch objects. Also
run ../test_batch.cpp against both implementations and relink the real
tests/contract/runtime_model/test_network_logic_split_profile.cpp to check
ordered replies, two network owners, logic separation, saturation, recovery
and callback-active stop.

## Experiment design

Compare fixed owner storage, immediate release (lazy), one idle block per
worker (cache1) and two (cache2). All on-demand arms share the same 64-block
process limit. Each run starts cold in its own process. All arms use the same
TCP_NODELAY and send-buffer settings. Pace four clients at 32 numbered
256-byte messages every 2 ms each, independently of replies. In the slow
scenario one client pauses reads for the first 160 ms. Track the same three
other clients in both scenarios. Verify actual server short writes or
would-block, complete byte counts and ordered recovery. Collect request
schedule lag, planned-to-received P99, both handoff tails, queue age, send
and segment counts, quota high-water and shutdown. Preserve all samples,
exclude only warmups and compare within balanced blocks. Hosted results
are for development only.


## Pinned two-arm follow-up

Use `study=affinity` on the diagnostic branch. A is immediate release
(`lazy`) and B retains one block per worker (`cache1`). The primary
measurement is scheduled-to-reply P99 for clients 1 to 3 during a pause
by client 0. Keep paced load as a control. Use the first four logical CPUs
in the initial allowed set. The base loop and clients share the first.
The logic thread and each of the two I/O owners use one of the other three.
These CPUs may share physical cores. No frequency or isolation guarantee.

Bind on thread startup, check a singleton mask and current CPU at entry
and exit. Start connections in client order before opening the timed gate.
Verify by peer port that clients 0 and 2 share the first owner and that
clients 1 and 3 share the second. No sampling or binding inside a send.
Only the isolated build copy installs an owner initialization hook.
The base still owns the profile and shutdown, workers own endpoints and
thread-local leases, and the single logic producer posts across domains.

Each host runs six sessions. Alternate the first scenario, warm up one
pair per scenario and session, then run eight adjacent pairs in four
ABBA or BAAB groups, two of each. Keep every measured pair. Report B/A,
separate AB and BA, retain the session effects and resample sessions
then whole reversal groups. Do not pool hosts. Check submission lag and
actual pressure before attributing latency changes to the allocator.
`test_affinity.py` checks order, placement, accounting and analysis.
Replay from this directory with `python3 -B affinity.py EVIDENCE`.
