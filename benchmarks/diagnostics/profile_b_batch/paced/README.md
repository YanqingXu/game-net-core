# Bounded on-demand storage and scheduled Profile B load

This is an isolated follow-up to the owner batching experiment. No changes
to Core, the registered benchmark, installed targets or HP0 eligibility.

## Contract

One process-wide budget admits at most 64 simultaneous blocks for the
experiment. Reserve the entire block before allocation, including timestamps.
Only the I/O owner of a generation may append or discard its bytes. Logic
publishes successful FIFO posts. No frame waits for unpublished work. Allocate
only to join an already admitted successor. Do not cache idle storage.
Preserve the 64-frame, 32 KiB bounds and the real endpoint's admission policy.

On quota or allocation failure, send a previously unsubmitted frame directly.
Never retry an endpoint refusal. A flush detaches its lease before a synchronous
send that may re-enter disconnect. Its span and bytes stay valid through the
call, including unwinding. Flush and discard both return the lease. Stale
callbacks, close and stop retain the previous generation and owner checks.
Require zero pending frames per route and no leases after both stop futures.

Before measuring, run test_storage.cpp for re-entry, allocation failure,
overload, exceptions, quota contention and 10,000 idle batch objects. Also
run ../test_batch.cpp against both implementations and relink the real
tests/contract/runtime_model/test_network_logic_split_profile.cpp to check
ordered replies, two network owners, logic separation, saturation, recovery
and callback-active stop.

## Experiment design

Compare server TCP_NODELAY alone, fixed owner storage, on-demand allocation
with 64 shared slots and a one-slot pressure control. All arms use the same
TCP_NODELAY and send-buffer settings. Pace four clients at 32 numbered
256-byte messages every 2 ms each, independently of replies. In the slow
scenario one client pauses reads for the first 160 ms. Track the same three
other clients in both scenarios. Verify actual server short writes or
would-block, complete byte counts and ordered recovery. Collect request
schedule lag, planned-to-received P99, both handoff tails, queue age, send
and segment counts, quota high-water and shutdown. Preserve all samples,
exclude only warmups and compare within balanced blocks. Hosted results
are for development only.
