# testing_rules.md

## CR6.3

Retain all earlier captures. Test split headers, block boundaries, body
corruption, truncation and overrun with the installed CR4 consumer. Check
Linux stage residency separately from TSan shadow and unclassified bytes.
Use instrumented and ordinary controls, including a pre-release observation.
Keep the 128 MiB total RSS cap, regular sampling and all CR6.1 gates.
Run independent TSan smoke repetitions and both full Release lanes.

## CR6.2

Repeat CR6.1 from new builds. Keep both original archives and the original
resource gates. Separate the full Windows diagnostic, paired resident-only
and shifted controls from qualification. A common module, thread count or
nearby timestamp cannot identify a start routine or a submitting component.
Test identity reuse, contradictory controls, chronology, terminal retirement,
stage order and page accounting in `tests/ci/test_gateway_origins.py`.

## CR6.1

Repeat the CR6 gates unchanged. Never use a diagnostic binary, compressed
workload, heap trim, discarded observation or adjusted OS counter to qualify.
Check diagnostic ticket identity, actual allocation balance, thread identity
and process exit separately. Preserve failed captures and pre-fix evidence.
Enforce the [stage storage contract](../docs/development/cr61-resource-attribution.md)
on every ticket for both platforms. Validate rehashed mutations in
`tests/ci/test_gateway_client_endurance.py` and diagnostic corruptions in
`tests/ci/test_gateway_recovery_resources.py`.

## CR6

Follow the [continuous recovery gate](../docs/development/cr6-client-endurance.md).
Match the source candidate on both platforms. Check 50 independent Release
rounds of CR1–5 and the 23 GW cases separately from the measured hour.
Require both monotonic clocks, uninterrupted resident identities and actual
receipts, scheduled restart, complete per-case replay, resource trends and
negative controls. No joining partial runs, counting warm-up or substituting
Debug, sanitizer or smoke results. Remote CI requires separate authorization.

## CR5

Exercise [same-address restart](../docs/development/cr5-gateway-restart.md)
on both backends. Prove overlap at the four exit windows using gates and
observed traffic. Check pre-seal admission, post-seal rejection, stale
controls, real receipt, revoked work, timer cleanup and repeated stop
outcomes independently. Replay negative traces and run the backend drain
contracts alongside the installed consumer.

## CR4

Run [coordinated reconnects](../docs/development/cr4-reconnect-isolation.md)
in the installed consumer on both backends. Freeze admission, queue, output,
retry and time limits first. Use actual socket pairs and binding history.
Require both original residents' receipts while all six logins wait and
again while each queue limit and slow-reader high water remain occupied.
Check rejection, retry, successive replacement, reclamation and a full
second cycle. Replay reordered worker notifications and invalid evidence.

## CR3

Run [session isolation](../docs/development/cr3-session-isolation.md)
separately from GW, CR1 and CR2 on both backends. Require two takeovers,
a generation-only refresh, a new session after offline and a healthy peer.
Release delayed work in reverse order. Check actual queue, handler,
management, network and client drops, including an old broadcast to a
still-open endpoint. Require original timer execution, a matching live
receipt for each reused sequence, released captures and zero online drain.

## CR2

Run [interrupted recovery](../docs/development/cr2-client-recovery.md) in
the same installed executable as CR1. Require actual EOF and reset, a
failed automatic attempt, a terminal explicit failure, two distinct stop
boundaries, full gateway execution with a partial client receipt and
healthy progress throughout. Reject missing or reordered evidence, silent
replay, stale binding, duplicate completion and successful final summaries
that contradict the event stream. Keep both backend archives separate.

## CR1

Run the [two-client round trip](../docs/development/cr1-tcp-client-gateway.md)
from the installed GW/OL consumer, separately from its 23-case inventory.
Require both join acknowledgements before business traffic, two heartbeat
updates, two numbered replies, one broadcast with two actual receipts and
two graceful client closes. Reconcile exact frames, original bindings,
request identities, thread roles and empty online state before drain.
Reject wrong identities, duplicate or missing events, impossible ordering
and contradictory cleanup even with a successful final line. Allow independent
worker order and admission/handler logging races. Save both backend traces.

## CR0

Follow the [recovery matrix](../docs/development/cr0-client-recovery.md).
Hold an actual peer open across cross-thread control admission and quit.
Re-enter all three public controls during disconnect after quit. On IOCP
repeat stop and request replacement between cancellation dequeue and
dispatch. Check both completion counters and weak-owner release. Stage
all standalone gateway sources, including explicitly built test targets.
Check the first close reason with and without a rejected mailbox overwrite.
Prove a queued connect cannot open a socket during drain. Check cancellation,
object and weak control block release while the loop still exists, well
before long deadlines. Expire the connect timeout before the first poll,
quit in its observer, then verify no terminal decision escapes cancellation.
Also require one terminal decision when the loop keeps running. Distinguish
disabling inside the decision observer from disabling after registration.
During gateway replacement, a stale heartbeat must
fail without advancing the current session's last activity.
Drive automatic and explicit replacement on real loopback. Require positive
progress on the replacement and reject an old origin. Use ordering gates for
the added cases, with timeouts only as watchdogs. Repeat on IOCP and epoll.
Keep the 23 installed GW cases independently verifiable. They supply the
server baseline, not evidence of a recovered TcpClient session.

## OL5

Use a single Release process for two warm-up and 100 measured waves.
Each wave includes one loaded barrier and 18 two-second resident exchanges
with full broadcast confirmation and resource reconciliation. Require
at least 3,600 measured seconds on both clocks and 3,400 complete temporary
lifetimes. Reject shortened runs, missing samples, restarts, duplicates,
wrong generations and unresolved work. Preserve the 23 short scenarios.

OL5.1 records the Windows join storage policy before launch. Require
per-class occupancy and requested bytes to remain fixed at every quiet
point from the second warm-up. Count the entire allocation in the process
measurements. Keep the original growth limits, including exactly 64 KiB
over three strictly increasing transitions. Reject page probes as formal
builds. Exercise independent page and storage controls in
`tests/ci/test_gateway_pages.py` and `tests/ci/test_gateway_soak.py`.

During replay require both classes to release slots and matching bytes
between load and quiet. Reconcile cumulative peaks separately from the
largest live connection. Require the coordinator's actual receipt order
and all temporary terminal events before reclamation. Preserve independent
worker and logic log interleavings. For page diagnostics check the tick
schedule and persistent thread identities across the online interval.

## OL4.1

Use a separate opt-in Windows diagnostic build for paired output allocation
traces. Require actual send boundaries, complete matching releases, ordered
process samples and the original lifecycle proof. Keep the previous drift,
sampling, warm-up and absolute limits. Run independent uninstrumented
Release confirmations and replay the original rejection cases. Publish
the expiry cohort only after all eight login receipts, owner send records
and corresponding pending output charges have settled. Check the 1 KiB
Windows read storage peak on every isolation connection at close.

## OL4

Enforce the five-thread minimum for every periodic and checkpoint sample
through the last quiet ticket. Allow workers to exit during the final drain.

Register the same-build calibration and resource policy before starting
the measured process. After two full warm-up cycles require at least three
more identical OL3 cycles without restart. Sample each loaded and quiet
phase as well as the periodic series. Require all five resource baselines,
bounded observer storage, resident continuity, no sustained growth and
one final drain. Reject missing, late, misattributed or contradictory data.

## OL3

Require all guest terminal and TCP close records and the two resident
recovery replies and broadcast receipts before publishing reclamation.

Per platform require at least two full cycles of the installed Release
consumer in one process. Exercise slow reads with same-worker and other-worker
replies, separate count and byte saturation, partial broadcast rollback and
clustered real expiry. Check limits while occupied, explicit rejection
reasons, resident wire order, successful reuse and resource settlement after
each phase. Replay both positive and mutated evidence. One cycle is smoke.

## OL2

The reclamation record follows both final resident broadcast receipts,
after delayed offline notifications and the last temporary disconnect.

Run one installed Release process per platform for at least 250 complete
rounds. Each round must prove four distinct temporary socket lifecycles,
two successful replacements and one in-handler revocation. Check delayed
B then A offline against live C, true idle expiry every 25 rounds starting
with round one, peer EOF otherwise, and a separate abortive disconnect.
Require resident progress and the OL0 quiet point before counting a round.
Reject partial, duplicate, cross-process or shortened evidence. Exercise
the checker against mutations of a separate two-round smoke trace.

## OL1

For OL1–OL4, reconcile each request within its window, round or phase.
Admission and handler logs may interleave. Both must precede output for
the same request. Exercise both interleavings and reject late prerequisites.

Run the installed Release gateway in continuous mode on each platform for
at least 600 seconds after both joins. Verify every complete window, the
same four owners, two bindings, peer sequences, bounded observer, and one
final drain. Check PID, binary identity and monotonic time independently.
Fail on gaps over five seconds, truncated evidence or restart. A shorter
smoke run does not satisfy the 600-second gate. Preserve GW's 23 tests.

## OL0

Keep the 23 installed GW cases. Before drain, prove online settlement in
binding (zero survivors), idle (one) and dispatch (two), then require a new
successful exchange. Validate each survivor's original binding and the
unique stop, final budget and cleanup records. Reject contradictory or
missing evidence even if a successful summary follows. Nonzero output at
stop admission can be legal. Check zero at final cleanup independently.
See the [online matrix](../docs/development/ol0-online-lifecycle.md) for
the separate single-instance gate. Do not pool restarted runs.

## GW5

Use one candidate for the Windows IOCP and Linux epoll Debug and Release
suites and the installed consumers. Add Linux sanitizer runs. Repeat every
Release scenario 50 times per platform. Separately run at least 30 minutes
per platform in one process, rotating the complete scenario set. Count only
finished cycles and verify the monotonic duration and all scenario records.
Negative controls must detect duplicate receipts, changed generations and
missing terminal events in otherwise successful evidence. Keep the isolated
CTest inventory unchanged.

## GW4

Run empty, idle and backlogged drains, timeout and immediate escalation,
callback stop with a committed batch, replacement under pressure and an
interrupted drain as eight separate processes. Assert initial and forced
counts, repeated result identity, peer bytes before EOF and independent
application cleanup. Prove overlap through explicit synchronization and
owner snapshots. Verify idle output budgets have settled before stopping,
even if the peer already received the login reply. Check the old offline
notification while the replacement is still indexed. Observe worker exit
and base cleanup independently of ServerDestroyed. Require all 23 gateway
cases in each current Release job.

## GW3

Extend the GW1 installed consumer with real slow-reader isolation, standalone
and TCP logic admission, broadcast budget rollback and cross-loop overload.
Require observed pressure and typed rejection at the intended boundary. Use
owner snapshots and positive control traffic while the constraint is active.
Check cleanup after release, new work after recovery and zero final occupancy.
Preserve the fifteen GW1 through GW3 scenarios on both platforms.

## GW2

Run six more processes in the GW1 project. Hold one old command in the queue,
handler, management inbox or endpoint queue, or retain a broadcast before or
after scheduling. Only the external coordinator releases bounded test gates.
Keep management responsive. Observe a real old disconnect after replacement,
both live indexes, the exact cancellation stage, and positive peer traffic up
to EOF. Check OfflineSession per original target, global and owner budgets
before reuse, and zero residues after drain. Preserve the same ten GW1 and
GW2 cases on both Release platforms.

## GW1

Build the gateway CTest project separately against an installed package.
Preserve the default suite and the two package smoke tests. Check actual
owner identities, observed input fragments, bounded continuations, command
execution, endpoint results and exact peer frames up to EOF. Exercise pending
frame and byte limits separately. Use the public session clock for expiry,
finite waits on the external coordinator and Release-active assertions.
Require a rejected late completion, an unaffected peer and final resource
counts. The installed consumer cannot use private harnesses or demo code.

## KCP-C4

The default-OFF/non-installed gamenet_kcp_validation and its supervisor obey
intents/usecases/kcp_capacity_endurance.intent.md. Six capacity/family smoke
profiles and 1800-second uninterrupted dual-family development runs retain actual
PID/RSS, heartbeat, native fault/terminal ledgers and zero cleanup. Release RSS
budgets and sanitizer diagnostic memory are distinct. Strict raw-file/JSONL
readback rejects missing phases, early exit, changed parameters/PID, fabricated
zero, nonzero residue and tampering. The existing TCP 1h/3h and HP0 fixed-lab
contracts retain their scopes. test_kcp_capacity_endurance.py and
test_kcp_validation_contract.py enforce evidence and physical build boundaries.

## KCP-C3

tests/integration/kcp/test_kcp_game_layers.cpp exercises real IPv4/IPv6 KCP and
distinct management/logic/network loops. Explicit barriers force pre-dispatch
and queued-task rebind, stale commands, pending refusal, full normal queues,
healthy-owner progress and shutdown. Assert typed terminal counts and exact
zero state; sleeps and fake endpoints cannot establish the C3 boundary. Include
the test in all five KCP lanes and the complete Clang TSan gate, updating exact
inventories and rejection contracts while retaining existing fuzz/interop gates.

The same C3 executable runs the churn case in IPv4 and IPv6 in ordinary CTest.
Its opt-in Release soak repeats the same case in alternating families for at
least 1800 seconds in one process. Require observed repeated ACK drops, stale
task revocation and healthy remote receive before release of each barrier.
Verify send terminals and drain real native I/O before checking owner residue.

## KCP-C2

tests/contract/kcp/test_kcp_transport_endpoint.cpp verifies actual endpoint sends,
bounded refusal, all close mappings, foreign mutation rejection, lifecycle close
under saturated ordinary admission, first reason, stale-generation isolation and
outliving-owner safety. tests/ci/kcp_examples.py executes both real examples on
IPv4/IPv6 with empty/fragmented messages and negative options/deadlines. The KCP
runner adds installed adapter discovery and physical OFF rejection to all five
existing lanes. The full Clang TSan gate now requires all 151 native tests; its
external atomic/race probes retain their original semantics. Existing independent
upstream interoperability, 20k protocol/session fuzz and optional regressions
remain required. No skipped case, sleep-based fake peer or copied summary
substitutes for real runtime evidence.

## UDP-C2

tests/contract/udp/test_udp_peer.cpp covers explicit admission, unique identity,
generation reuse, stale handle/receipt isolation, per-peer/global packet+byte
bounds, idle expiry, ordinary-post failure, saturated foreign lifecycle close,
reentry/throw/release, exactly-once output/peer terminal and zero residue.
The same contract forces foreign quit between C2 registration and C1 start,
and foreign close/stop/last-wrapper release after a target slot was scanned.
Default and single-slot/small-turn configurations must settle without rescue
signals, preserve first close reasons and exact send ledgers, retire lifecycle
nodes/native storage and expire weak state observations.
Owner/foreign quit, with and without normal-queue saturation, must additionally
leave no TimerQueue registrations before stopped and after wrapper release.
tests/integration/udp/test_udp_peer_stress.cpp proves real refusal/recovery,
round-robin progress and repeated generations on Windows IOCP/Linux epoll.
tests/support/UdpPeerSequence.h and tests/fuzz/udp/fuzz_udp_peer.cpp compare
production state against independent per-admission callback and byte ledgers;
fixed sequences and 20,000 bounded fuzz units retain seed/corpus/log/hash proof.
Independent Python peers cover both families and explicit source registration.
Run Windows/Linux, ASan/UBSan/TSan, ON/OFF package isolation and existing regressions.

## UDP-C1

tests/unit/udp/test_udp_options.cpp, tests/contract/udp/test_udp_socket.cpp and tests/integration/udp/test_udp_stress.cpp enforce dual-family empty/truncated packets, count/byte/turn limits, cross-thread saturation, reentry/release, one completion per accepted send, quit/native cancellation and zero cleanup. Independent UDP peers and ON/OFF consumers execute Windows/Linux and sanitizers. Bursts actually refuse/recover; timers/second socket progress; fresh generations expire without stale callbacks.

## WS-C3 state sequences and real pressure

tests/contract/websocket/test_websocket_session.cpp executes the shared bounded
state runner with fixed action seeds; tests/fuzz/websocket/fuzz_websocket_session.cpp
mutates the same runner. Per-action independent byte/callback/generation ledgers
enforce caps, refusal rollback, reentry/release, one terminal and zero cleanup.
Real pressure in tests/integration/websocket/test_websocket_tcp.cpp and
tests/integration/websocket_tls/test_websocket_tls_tcp.cpp must force actual
refusal, recover all admitted data and a probe, alternate clean/abrupt closes,
replay stale callbacks while a new connection is live and retire all weak handles.
Execute Windows/Linux, ASan/UBSan/TSan and independent peers. Fuzz retains exact
source/run, seed, units and crash inputs; neither mock network performance nor a
successful process without the exact execution count is passing evidence.

## WS-C2 optional WSS composition

tests/contract/websocket_tls/test_websocket_tls_session.cpp and
tests/integration/websocket_tls/test_websocket_tls_tcp.cpp enforce TLS-before-
Upgrade, trusted-client CA/name/expiry refusal, TLS/Upgrade/Close/TLS-shutdown
deadlines, WS/TLS/TCP backpressure and recovery, layered Close/close_notify,
abrupt/truncated EOF, reentry/release, exactly one terminal and zero residue.
Independent pinned WSS clients run on Windows/Linux and all three sanitizer
profiles. Installed dual-ON, WS-only, TLS-only and OFF packages must retain
OpenSSL-free Core/WS discovery and reject unavailable WSS for the right reason.
Existing ws contracts and WS/RPC/HP1 fuzz remain required regression evidence.

## WS-C1 bounded server protocol

Enforce strict HTTP Upgrade and canonical key/length/masking, fragment/control
interleaving, UTF-8 and close codes with deterministic segmentation tests and
bounded fuzz. Real sockets must exercise control-output refusal/recovery, EOF
budget continuations, queue/timer rejection, callback re-entry/release and exactly
one terminal with zero input/fragment/control residue. Execute Windows/Linux,
sanitizers and an independent external WebSocket client. Validate optional ON/OFF
installed isolation; no skipped/fallback case counts as evidence.

## RPC-C3 fuzz and stateful regression

Codec fuzz checks an independent wire oracle and canonical round trips. Channel
fuzz and fixed-seed contracts share a bounded owner-local sequence runner with
an independent call ledger: no rejected callback, one terminal per admission,
exact pending bytes/count after each action and zero inbound/outgoing residue
after close and continuation retirement. Do not use short wall-clock deadlines
or sleeping as fuzz input semantics. Preserve failing bytes and actual execution
counts; a successful process exit without the exact run count is insufficient.
Real TCP and OpenSSL RPC/TLS stress must demonstrate send rejection followed by
read recovery/probe success across fresh connection generations, alternate cancel
and pending disconnect, and prove no callback/weak lifetime leaks. Run on Windows
IOCP/Linux epoll and sanitizers. Finite stress cannot satisfy endurance/HP0 gates.

## RPC-C2 optional RPC/TLS composition

Preserve default TCP regression and run real OpenSSL session/TCP contracts on
Windows/Linux and sanitizers. Enforce no pre-handshake pending/callback ownership,
certificate/name/expiry and timeout rejection, request timeout/cancel/late reply,
pending and TLS/TCP output saturation/recovery, abrupt down, re-entry, context
release and exactly-once settlement. An independent OpenSSL peer batches RPC
frames then closes to prove fairness continuations retire before session closed.
Validate separate installed rpc_tls discovery and Core/RPC-only isolation in ON
and OFF packages. No skipped or fallback TLS scenario counts as passing evidence.

## TLS-C1 optional real-OpenSSL contracts

TLS-enabled unit/contract/TCP integration tests must exercise OpenSSL, not a
fallback. Cover authenticated fragmented handshake, CA/name/expiry rejection,
WANT retry, output/input limits, pause/resume recovery, handler re-entry and
release, notification loss, handshake/close deadlines, close_notify drain and
truncation. Run Windows IOCP/Linux epoll and sanitizers. Separately prove OFF
finds no OpenSSL/exports no TLS, and ON installed component consumers link.

## RPC-C1 callback terminal contracts

RPC tests named by the active intent run on Windows IOCP and Linux epoll.
Real TCP coverage includes timeout/cancel/late response, disconnect races,
pending count/byte saturation and recovery, exactly-once completion, deferred
reply duplication, malformed/partial frames, re-entry/exception containment,
bounded continuation rejection and owner shutdown. Installed consumers link
GameNet::rpc. Sanitizers complement development evidence, not release or
fixed-lab performance evidence.

## 1. Testing Philosophy
Tests are not only correctness checks.
They are executable contracts.

## 2. Required Test Categories
Each core module should have:
- unit test
- contract test
- failure-path test
- threading-related test if cross-thread behavior exists

## 2.1 Test Layering
Tests should live in:
- `tests/unit/<module>/`
- `tests/contract/<module>/`
- `tests/integration/<module>/`

Layer meaning:
- unit = local logic and small invariants
- contract = public API, lifecycle, thread-affinity, callback ordering
- integration = end-to-end main path validation across modules

## 3. Unit Test Focus
Unit tests verify:
- local logic
- state transitions
- boundary behavior
- small invariants

## 4. Contract Test Focus
Contract tests verify:
- public API guarantees
- module interaction promises
- lifecycle constraints
- thread-affinity behavior
- callback ordering where relevant

The TcpConnection graceful-close regression contract is
`tests/contract/tcp_connection/test_tcp_connection_cross_thread_shutdown.cpp`.
It must hold owner dispatch while a producer sends then shuts down, prove all
accepted bytes arrive before EOF, and cover direct completion, multiple
one-functor rounds, rejected write-complete notification admission, concurrent
send-versus-close decisions, and exact zero-reservation settlement on both
Linux/epoll and Windows/IOCP.
Its malloc/free-backed allocation replacements must continue to pause the real
payload copy after admission and inject `std::bad_alloc`; neither path may be
skipped under sanitizers. Clang TSan links its complete shared runtime for this
one test, with a build RPATH to the compiler's runtime directory, so ELF symbol
interposition preserves the replacements without duplicate static definitions.
Other targets retain their existing sanitizer linkage. Keep instrumentation and
malloc/free interception enabled; no sanitizer suppression replaces this gate.
The dedicated Clang 18 TSan CI gate executes the entire 151-test KCP/UDP-enabled
inventory, separately from the existing GCC configuration. Its external
allocation probe must pass atomic accesses and diagnose deliberate non-atomic
heap accesses with exit 66 and malloc/custom-new stacks. Do not add the probe to
CTest or shorten the inventory. Archive exact toolchain/source/run identities,
commands, JUnit, linkage and diagnostics; reject stale, incomplete, skipped,
suppressed, tampered or incorrectly successful probe evidence on readback.

## 5. EventLoop Required Test Examples
- runInLoop executes immediately on same thread
- queueInLoop executes later on loop thread
- cross-thread queueInLoop wakes blocked loop
- quit exits loop safely
- normal-plus-reserved saturation still admits registered control notifications
- control-source registration capacity is finite
- repeated same-source notifications coalesce and self-notify is non-recursive
- control callback exceptions do not suppress other sources
- notify-versus-quit races prove Accepted work is drained and rejected work
  returns Shutdown/OwnerUnavailable
- dynamic lifecycle attach/detach with committed-notify linearization
- dirty-set coalescing, generation/ABA rejection, callback self-signal, and
  callback-frame-safe reclamation
- on IOCP and epoll, a lifecycle callback that detaches itself and a dirty
  peer before throwing must report Lifecycle once. A Quit policy must drain
  that committed peer exactly once and release its callback before Shutdown.
- a dirty population larger than the lifecycle budget self-reschedules while
  ready I/O/timers retain service
- an active batch larger than its budget survives across owner-loop rounds,
  and an intervening phase destroys an undispatched Channel only after its
  indexed slot is invalidated
- expired-timer and control populations larger than their budgets yield to
  accepted functors and publish exact drained/remaining plus exhausted metrics
- repeating timers prove legacy fixed-delay ordering and deterministic
  fixed-rate cadence with an exact maximum catch-up count followed by skip
- bucketed deadlines prove no-early expiration, generation-safe replacement,
  exact budget continuation, large-future-population isolation, clear, and
  owner-thread enforcement
- EventLoopThreadPool contracts cover round-robin, exact least-connection load
  commit/release, pending-functor queue-lag preference with rotating ties, and
  deterministic non-empty-key consistent hashing
- EventLoopThreadPool negative contracts cover non-negative thread counts,
  base-loop-only configuration, immutable Started configuration, repeated-start
  rejection without duplicate workers, zero-thread initialization, partial-
  start rollback, and legal stop/restart with unchanged load accounting
- one deterministic sustained-source contract keeps active I/O, timer,
  control, lifecycle, and functor work pending together for multiple rounds;
  every source advances once per round in documented order with callback depth
  one
- Windows cancel-versus-quit consumes the real IOCP completion before Shutdown
- Windows AcceptEx/ConnectEx cancellation in the same owner-loop callback as
  destruction and quit releases outstanding, retained-storage, Channel, and
  owner-guard counts before Shutdown
- Windows multi-producer wakeup bursts distinguish logical notifications from
  physical completion packets and prove one packet while pending
- a configured IOCP dequeue width below 64 must bound each kernel poll while
  preserving exact Accept/read/write identities and obligations across rounds
- deterministic hooks place a producer immediately before and after the owner
  clears IOCP wakeup-pending; accepted work must execute in both cases
- Windows wakeup self-rearm plus quit must drain accepted work and leave no
  pending physical packet before Shutdown
- the source-private Engine contract rejects foreign-thread mutation, reports
  Running/Quiescing admission distinctly, and preserves cross-thread wakeup as
  its only direct producer operation
- a committed completion submission plus cancellation retains its lease until
  an actual terminal packet is drained during quit; a backend without
  Completion capability returns RejectedUnsupported without acquiring a lease
- the native Completion Engine contract proves nonzero operation generation,
  one terminal notice per Accepted generation, duplicate/rejected packet
  filtering, terminal status, owner-side transport bookkeeping, observer
  revocation, batch-owned lease retirement, direct EventLoop consumption of all
  four Accept/Connect/Read/Write kinds without fake Channel callbacks, one-budget
  continuation, and consumer-side terminal retirement even after observer
  generation replacement
- the Poller contract must exercise Windows completion progress through the
  production Engine wait/dispatch seam, prove same-Channel notices remain
  distinct, and assert zero fake Channel callbacks; source guards reject every
  legacy publisher, intrusive operation link, and Channel storage implementation
- the lifecycle-hub contract must observe the exact
  Running/Quiescing/FinalDraining/Shutdown order and re-enter `quit()` during
  FinalDraining to prove the public phase cannot rewind
- one budgeted Engine notice batch combines callback-local close, stale
  remove/re-register invalidation, callback exception containment, and a later
  continuation round with exact drained/remaining/exhausted metrics
- the legacy public IOCP dequeue option maps to source-private Engine backend
  capacity while `maxActiveChannelsPerIteration` remains the independent
  EventLoop dispatch budget
- the epoll Readiness Engine contract must prove nonzero registration identity,
  stable generation across interest disable/re-enable, a new generation after
  remove/re-register, stale-token rejection, and exact-fd/target cancellation
- multiple native masks for one current generation merge into one typed notice,
  while a queued mask for an interest that has since been removed is filtered;
  a fixed wait capacity reports exhaustion and later waits expose every ready
  source without invoking a callback inside the port
- level-triggered readiness repeats until the application consumes the source;
  the port consumes no payload, and the application still observes EAGAIN after
  draining it
- Linux cross-thread Engine wakeup is owned and drained by the readiness port,
  emits no user notice, and preserves EventLoop's wakeup observation; every
  other direct port operation rejects a foreign thread
- the default-off IOE-X1 contract must use a real Linux io_uring fd and exercise
  one-shot Accept, Recv, and Send end to end; a model-only queue is insufficient
- the contract fills the finite native SQ before flush and observes a typed
  `SubmissionQueueFull` without an overflow allocation or fallback, then proves
  accepted work still completes after flush
- the Engine contract uses allocation failure injection after construction
  to verify target and cancel publication and terminal notice transfer across
  repeated queue reuse. It separates payload preparation from queue storage,
  fills the actual kernel SQ and checks retention across odd notice capacities
- mixed cancellation during shutdown must drain a burst larger than the
  mapped CQ and retain each target notice exactly once until taken
- a pending Recv is canceled during quiesce. The internal ASYNC_CANCEL CQE and
  the target `ECANCELED` CQE are counted separately, the target emits exactly
  one Cancelled notice, its lease remains live until notice transfer, and
  Shutdown waits for all staged/active/cancel obligations
- static governance keeps epoll as the normal Linux Core path and rejects
  multishot, provided-buffer selection, registered/fixed files, zero-copy Send,
  SQPOLL, install/export, or a Windows experimental fallback in IOE-X1
- the IOE-X1 directional benchmark is opt-in, Linux-only, non-installed, and
  absent from CTest; each successful sample must account for exactly two
  accepted and terminal one-shot operations per round trip, zero fallback,
  zero residual active operation/notice/owned-byte state, ordered percentile
  output, and a drained shutdown
- the IOE-X2 contract must use the real ring descriptor as a borrowed Channel
  source and complete one Recv/Send chain through EventLoop without directly
  calling Engine wait from the test
- the same contract leaves a second Recv pending, calls EventLoop quit from a
  completion consumer, and proves the automatically committed lifecycle
  participant cancels and terminally consumes it before Pump stop and
  EventLoop Shutdown; its lease remains live through that consumer frame
- dispatch capacity and CQ capacity are configured independently. More ready
  terminal notices than one pump turn must continue through the lifecycle lane
  without recursive consumer entry, pending-functor use, or lost completion
- injected/transient drive or consumer failure must be observable and may
  converge only as drained-after-failure; no failure path may detach the ring
  Channel, release an operation lease, or publish a drained future while any
  Engine obligation or decoded notice remains
- sustained IOE-X2 submission faults must bound idle retries during Running
  and quit, deliver a completed prefix independently of the pending suffix,
  and recover without duplicate notices or abandoned cancellation requests
- the IOE-X3 contract must use a real established stream socket and prove the
  driver never has more than one Recv and one Send identity active. A message
  callback pauses re-entrantly, peer input remains unread without repost, and
  resume posts exactly one replacement after cancellation/terminal retirement
- the same contract fills finite send-byte and segment admission, observes the
  exact typed rejection without fallback, drains accepted segments in FIFO
  order, and verifies partial-send bookkeeping cannot underflow or reorder
- explicit close and EventLoop quit each leave a real Recv pending, consume its
  target cancellation terminal, retain the socket until Pump physical stop,
  publish one first close reason, invoke one close consumer in Stopped state,
  and converge active operations, notices, owned bytes, and pending send bytes
  to zero. Foreign-thread mutation and throwing message callbacks are rejected
  or contained without callback-after-stop
- the IOE-X4 contract must use two simultaneous real loopback TCP connections
  on one Hub/Pump. Both own one Recv, both make send progress, and Pump metrics
  prove one shared Engine rather than a ring/Channel per connection
- filling one route's byte/segment budgets must return its exact typed rejection
  while the neighbor still admits and drains FIFO output; exceeding the separate
  Hub byte budget rolls back only the rejected call and preserves both routes'
  exact pending-byte accounting
- closing the saturated route cancels only its identities. The neighbor must
  receive and send afterward. The retired slot is then reused with a new
  generation from a close-callback re-entry; the old identity is stale and can
  neither send, close, nor hit replacement callbacks
- a second scenario quits EventLoop with two pending Recvs and accepted sends.
  Both connection futures must publish `EventLoopQuiescing`, every socket and
  fixed operation route must retire, aggregate/per-route bytes reach zero, and
  the Hub future plus Pump summary precede EventLoop Shutdown. Foreign mutation,
  connection-capacity rejection, and rejected-fd ownership rollback are direct
  assertions
- the IOE-X5 capacity contract must simultaneously admit exactly 256 real TCP
  routes to one Hub, close and generation-replace exactly 64, and prove all 192
  retained routes receive and send after replacement has begun. Old identities
  must reject without touching replacements
- capacity evidence must reconcile 320 connection futures and socket closes,
  exact initial/replacement/retained callback counts, every accepted send byte,
  a 256 active-route high-water mark, zero active operation-route entries, zero
  aggregate pending bytes, and zero Engine active/ready/owned-byte residue
- focused soak repeats the capacity/churn contract under ASan/UBSan and TSan.
  Its opt-in Release benchmark emits validated structured evidence and remains
  outside CTest; directional epoll comparison cannot by itself promote a public
  selector or production adapter
- the IOE-X6 cross-backend contract must use two real loopback TCP connections:
  one production epoll `TcpConnection`, one Hub-backed semantic adapter. Both
  exceed the same connection-local hard limit, cross high water, stop reading,
  resume at low water, deliver peer input, and permit callback-reentrant send
  plus forced close on their one owner EventLoop
- both paths publish `ForcedShutdown` once, reach `Closed` with zero pending
  output, and reject post-close send. The adapter future must already be ready
  and its Hub socket closed when close observers run; Hub stop must leave zero
  routes, operations, notices, and owned bytes
- a separate observer-lifetime case destroys the adapter with a real Recv
  pending. No adapter callback may run afterward, while the retained future
  must still report forced terminal close and zero physical Hub residue
- the IOE-X7 graceful case must place real accepted output behind a constrained
  TCP send buffer, request graceful shutdown before peer drain, reject new send,
  and prove both production epoll and Adapter peers receive the complete payload
  followed by local EOF. Each peer then sends data after observing that EOF and
  half-closes; both owners must deliver the inbound data before terminal close
- Adapter metrics must report one graceful request and one native write
  half-close, zero discarded accepted bytes, one peer-EOF physical terminal,
  `GracefulShutdown` semantic close info, future-before-close-callback ordering,
  and zero Hub/Engine residue. Repeated shutdown plus force escalation must
  retain `GracefulShutdown` while cancelling/draining the remaining Recv once
- the IOE-X8 cross-thread contract must call production `TcpConnection` and the
  Adapter from non-owner threads over real loopback TCP. A send accepted before
  graceful shutdown must reach the peer before EOF; callbacks remain on the
  owner and terminal publication remains single-shot
- a finite Adapter mailbox fixture must deterministically fill without running
  the owner, return `SchedulingQueueFull`/`QueueFull` without retaining rejected
  work, then recover after a bounded drain. Concurrent graceful/force requests
  must retain the first admitted reason and reject later send
- observer-revocation and owner-quit cases must leave no pending command,
  reserved byte, route, operation, notice, socket, or owned-byte residue. Tests
  must join active facade calls before owner destruction and must prove no
  accepted command retains or invokes the dead observer
- the IOE-X9 listener contract must use real AF_INET loopback sockets and drive
  production epoll `TcpServer` plus the shared-Pump listener through the same
  bind/listen, client connect, echo, peer close, and owner stop observations.
  Both paths must invoke user callbacks on their owner and publish one terminal
- an Adapter/Hub fixture must arm a finite one-shot Accept window, accept a
  burst up to route capacity, reject and close overflow accepted fds, retire
  the active routes, then admit a replacement wave without stale generation
  delivery. Callback re-entry may stop the listener or Hub and must not rearm
- deterministic operation pressure must reject the first Accept arm with a
  typed result and a ready listener summary, closing the transferred listener
  once while existing routes remain valid. Explicit stop and EventLoop quit
  must cancel every exact Accept, publish listener-before-Hub stop, and leave
  zero active Accept/route/operation/notice/fd/byte state under normal,
  ASan/UBSan, TSan, and focused repeat gates
- the IOE-X10 listener decision fixes 256 concurrent active routes, Hub route
  capacity 256, `maxPendingAccepts == 32`, four churn waves replacing exactly
  64 routes, 100 measured echo round trips per active route and wave, and a
  64-byte payload. A runner or environment that cannot execute those values
  records `DEFER`; it must not lower them and report success
- production epoll and the source-private completion listener must execute the
  same bounded connection/churn/echo state machine in Release on one machine,
  compiler, build, client topology, and CPU-affinity set. Each backend receives
  one full unrecorded warm-up and five retained samples; formal pairs alternate
  which backend runs first and preserve the exact run order
- every X10 sample must validate connect/echo/close totals, completion rate,
  throughput, ordered P50/P99/P999 latency, fd/route/Accept/Recv/Send/pending-
  byte/Engine-owned-byte/RSS high-water observations, typed capacity and SQ
  rejection counts plus recovery, shutdown latency, and zero listener/route/
  operation/notice/fd/pending-byte/Engine-owned-byte residue. Epoll operation
  fields are explicitly unavailable and cannot be synthesized from readiness
- the X10 evidence manifest records CPU, kernel, compiler, build type, affinity,
  warm-up count, interleaving order, five hashes per backend, medians, and every
  validation check. Missing/invalid samples, correctness/accounting/recovery/
  lifecycle failure, nonzero residue, or metadata drift forces `DEFER`; only a
  complete valid set may record narrowly scoped `PROMOTE` for later source-
  private shaping, never a public selector or production replacement
- the ARCH-G1 Hub observation regression contract invokes `listening`,
  `listenerMetrics`, `phase`, and `metrics` from a real foreign thread and
  requires every call to reject before reading owner state; owner-side queries
  and shutdown must remain valid afterward
- the IOE-X11 contract must use a real loopback TCP listener created by the
  source-private Server. It proves the recorded ephemeral bind address accepts,
  each accepted socket settles into exactly one semantic Adapter, echo and
  connection callbacks remain on the owner, and callback-reentrant graceful
  stop drains accepted bytes through peer-observed EOF before terminal close
- the same Server contract force-escalates a graceful stop with a pending Recv,
  preserves the first graceful close reason, retires provisional/active
  Adapters exactly once, and publishes listener-before-Adapter-before-Hub-before-
  Server convergence with zero operation/notice/socket/pending-byte/owned-byte
  residue. Typed bind/listen failure and foreign-thread mutation must leave the
  Server capable of a complete owner-side stop
- the IOE-X12 contract uses one real loopback accept owner and at least two real
  worker EventLoops. It records worker identity from callbacks and proves four
  RoundRobin connections alternate owners, established echo/close callbacks
  never return to the accept owner, and physical close retires each exact load
- separate deterministic cases prove rotating-tie LeastConnections after one
  worker stays loaded, QueueLag avoids a worker with older queued work, and
  ConsistentHash maps repeated connections from the same peer IP to one stable
  worker. Tests must exercise the production selector for all policies except
  the explicitly mirrored LeastConnections load accounting
- with `maxPendingHandoffs == 1`, a blocked worker keeps one accepted envelope
  pending while the next accepted fd is rejected and closed without an
  overflow queue. A separately quiesced worker makes EventLoop post return a
  shutdown result; both cases must reconcile pending/load metrics and allow
  later listener-first stop
- X12 graceful/force and owner-quit cases require listener retirement before
  worker stop, exact settlement of all accepted posts, owner-side destruction
  of every worker Hub/Pump before thread-pool join, and zero listener, handoff,
  route, operation, notice, fd, pending-byte, and Engine-owned-byte residue
  under normal, focused repeat, ASan/UBSan, and TSan gates
- the IOE-X13 contract must use real AF_INET loopback sockets and prove the
  Engine emits `IoUringOperationKind::Connect` as one typed terminal operation,
  with the copied destination address and attempt lease retained through
  success, failure, or cancellation. No readiness Channel, blocking connect,
  detached worker, or borrowed post-submission address is allowed
- one success/echo case drives production `TcpClient` and the source-private
  Client against equivalent native peers and compares the common connected,
  message, disconnected, and terminal ordering. Backend-specific operation
  metrics remain explicit rather than fabricated for production epoll
- a refused endpoint must emit ConnectAttempt/ConnectFailed/RetryScheduled,
  recover after a real listener starts, reset bounded exponential backoff after
  success, and establish only one Adapter. A terminal no-retry failure must emit
  TerminalFailure once and allow callback-reentrant fresh connect
- an explicitly present zero timeout must deterministically cancel its exact
  submitted Connect before connection publication, emit ConnectTimeout once,
  and leave the socket owned until the cancellation target terminal. A restart
  or disconnect racing success must make the old generation stale, close or
  retire it once, and prevent old settlement, retry, or callback publication
- ConnectSuccess, ConnectFailed, timeout, connection, message, and close
  observers must re-enter restart/disconnect/stop without recursive drain or
  state overwrite. EventLoop quit with a pending attempt or established route
  must retire timer, Connect, Adapter, Route, Hub, operation, notice, socket,
  command, pending-byte, and Engine-owned-byte state before Shutdown
- the X13 focused contract runs repeatedly normally and with ASan/UBSan and
  TSan. Default Linux/Windows suites, Linux-only option rejection/install
  isolation, stable API zero-diff, scope, intent, CI inventory, and governance
  guards remain mandatory
- the IOE-X14 contract is one portable source registered in every default
  Linux and Windows test inventory. It must exercise the production
  `TcpServer`/`TcpClient` path selected by that platform and, only when Linux
  experimental support is enabled, execute equivalent source-private io_uring
  Server/Client runners in the same binary
- each X14 backend runner uses real AF_INET loopback and a single-operator raw
  peer socket to create deterministic finite output pressure. Any fixture that
  hands the socket between an owner callback and peer thread must prove that
  transfer with explicit release/acquire synchronization. The runner proves one
  typed overload rejection, accepted foreign Send before accepted foreign
  graceful Shutdown, high-water read pause, no inbound callback while paused,
  low-water resume, complete accepted-output delivery before peer-observed EOF,
  continued inbound delivery, one immutable `GracefulShutdown` close reason,
  and rejection of post-shutdown Send
- the portable comparison is semantic, not structural: callback owner/order,
  admission class, bytes, pause/resume, half-close, close reason, and terminal
  publication must agree. Readiness masks, IOCP packets, CQEs, operation counts,
  batching, native buffer sizes, and backend diagnostics must remain separately
  asserted or explicitly unavailable, never filled with invented equivalents
- X14 Server stop and Client stop/destruction must follow terminal connection
  observation. Production stop futures must be ready with zero active
  connections and pending output; experimental summaries must additionally
  reconcile zero listener, Connect, Adapter, Route, Hub, operation, notice,
  socket, timer, command, pending-byte, and Engine-owned-byte residue. The
  focused contract runs repeatedly normally and under the applicable Linux
  ASan/UBSan and TSan gates, while the full default suite runs on Windows IOCP
- X15 must prove two different install trees: default Linux contains no
  experimental target/header/library and rejects the requested component;
  experimental-enabled Linux contains the canonical
  `GameNet::experimental_io_uring` target plus the exact Server/Client header
  closure, and its independent consumer configures, builds, links, and runs
- Windows keeps rejecting `GAMENET_ENABLE_EXPERIMENTAL=ON` and therefore cannot
  publish an experimental component. The stable manifest and its v0.3
  compatibility diff remain unchanged; a separate experimental manifest must
  exactly fingerprint every installed experimental header and reject missing,
  extra, renamed, or modified entries
- a deterministic subprocess destruction contract holds a real accepted Recv
  and lease, invokes Pump destruction before physical stop, and requires an
  immediate fail-fast result rather than the historical 250 ms owner wait or
  source/slot cleanup. The normal owner-quit companion must still deliver one
  cancellation terminal, retain the lease through its consumer, publish the
  stop future, detach sources, and reach zero residue before legal destruction
- a drained standalone Engine destroyed from a real foreign thread must fail
  fast, proving owner-only destruction is independent of residue checks. A
  separate Pump construction contract closes the EventLoop readiness plane so
  ring-fd Channel registration rejects, then requires the original exception,
  zero attached lifecycle nodes, and clean empty-Engine rollback without
  termination or a timed wait
- injected completion-consumer/drive failure may mark `DrainedAfterFailure`
  only after the same terminal retirement and zero-residue checks. It cannot
  make an early destructor legal or detach Channel/lifecycle sources while an
  operation, notice, callback frame, or lease remains

## 5.1 Runtime Profile Required Test Examples
- Profile clients that start a nonblocking connect share one deadline for
  connection progress and the complete write. A pending first write can be
  retried until that deadline. Partial progress never resets the deadline.
- the cross-Profile integration contract must execute the same real framed TCP
  echo and graceful-stop lifecycle through Profiles A/B/C/D, compare a narrow
  normalized outcome, and still assert each Profile's distinct handoff,
  cadence, cell-retirement, and owner/generation invariants; source-level API
  similarity or four individually green contracts is not evidence for an
  installed common Profile surface
- Profile A uses one real TcpServer with zero worker loops and proves accept,
  connection, framing, handler, reply, and close callbacks stay on the caller's
  EventLoop owner thread
- a five-frame input with a two-frame dispatch budget must advance as 2/2/1
  through same-owner continuations, preserve order, and report zero cross-domain
  handoffs
- saturation of the owner continuation queue closes with overload and never
  recursively invokes the remaining handler
- a deterministic handler wall-time violation is observed once, prevents the
  next frame from running, and converges to close; the test does not describe
  the violating sleep as safe application behavior
- protocol/response-size and TcpConnection output-hard-limit failures close
  with exact metrics and release all per-connection Profile state
- callback-reentrant stop revokes later handler/reply/continuation work and its
  TcpServer completion future becomes ready after EventLoop final drain
- the Profile support/example targets remain non-installed and the same-line
  stable API manifest remains unchanged
- Profile B uses one real TcpServer with at least two network workers plus a
  distinct logic EventLoop and observes two connection-owner executor ids,
  exactly one logic handler owner, and zero owner violations
- while the logic owner is deliberately occupied, ten accepted commands must
  create one producer wake post and nine merged wake requests; a two-command
  drain budget processes the backlog through bounded continuations and preserves
  per-connection reply order
- queue saturation during a slow logic handler closes the affected connection,
  stale queued/output generations are dropped, the queue returns to zero, and
  a fresh connection subsequently completes without inline fallback
- QueueFull, PayloadTooLarge, Stopped, logic post rejection, endpoint post
  rejection, and endpoint overload have distinct metrics/terminal policies;
  Accepted queue work is executed, generation-dropped, or counted at stop
- Profile B metrics expose network-to-logic and logic-to-network P99/P999,
  maximum observed queue age, queue high-water marks, coalescing, continuations,
  stale drops, and cross-domain handoff counts with fixed/bounded storage
- callback-active stop leaves the logic future pending until the handler
  returns, revokes its output, discards bounded backlog, and converges together
  with TcpServer's network future before either caller-owned loop is destroyed
- Profile C uses two real network owners plus one distinct tick owner and proves
  commands admitted before the first fixed-rate deadline invoke no handler
- five queued commands with `maxCommandsPerTick == 2` advance in 2/2/1 tick
  batches, preserve per-route output order, and never create a per-command logic
  wake or inline drain
- a deterministic tick overrun under `FixedRateBoundedCatchUp` executes no more
  than the configured consecutive catch-up count, records the replay, then
  records skipped cadence points and returns to a future deadline
- skip-missed mode records zero catch-up ticks; invalid skip/catch-up option
  combinations are rejected before TcpServer start
- Profile C queue saturation closes one route, queued generations become stale,
  later ticks return queue depth to zero, and a fresh route succeeds
- callback-active stop cancels/counts queued backlog, keeps the logic future
  pending through the committed tick and cadence retirement, revokes output,
  publishes bounded shutdown convergence time, and records exactly one timer-
  cancellation outcome even when the retiring callback races the accepted stop
  post
- Profile C metrics expose fixed-storage tick jitter P50/P99/P999, duration and
  queue-age P99/P999, max queue age/commands per tick, catch-up/skip/overrun,
  typed failures, owner violations, and exact cross-domain handoffs
- Profile D uses two real network owners and two distinct logic cell owners;
  metrics and handler observations prove the policies are independent
- one connection submits stable player/room/scene keys that select two cells
  without changing its captured network owner; two connections on different
  network owners using one key select the same logic cell
- each cell assigns a strict monotonic sequence. An event command behind a
  fixed-tick command cannot overtake it, while an event-only command on another
  cell progresses before that tick; cross-cell global ordering is not asserted
- per-cell saturation closes only the affected route and leaves a different
  cell able to accept/process work; key, router, queue, post, handler, output,
  and stopped failures remain distinguishable
- callback-active stop closes/discards every bounded cell queue, revokes active
  output, keeps the aggregate logic future pending through committed work and
  all timer retirements, then reports exact per-cell/aggregate drops
- Profile D support/example/benchmark targets remain non-installed and the
  structured stable public API diff remains empty

## 6. Channel Required Test Examples
- handleEvent dispatches correct callback by revents
- tied owner expired => dangerous callback path blocked
- update/remove workflow respects loop-thread contract
- deterministic two-entry active batch where the first callback removes and
  destroys the not-yet-dispatched tied owner
- current callback self-remove and owner release
- same-fd replacement survives an explicitly rejected stale repeated remove
- combined readiness stops after remove/re-register changes the registration
  generation

## 7. Poller Required Test Examples
- updateChannel registers correctly
- removeChannel unregisters correctly
- poll returns active channels accurately
- invalid removal path is detected or guarded
- Windows bounded batch dequeue with more than 64 completion packets, an
  interleaved wakeup, exact outstanding-operation release, distinct typed
  same-Channel read/write consumers, zero fake readiness callbacks, and
  terminal error preservation after the first consumer removes the Channel
- Windows wakeup coalescing remains allocation-free, does not truncate the
  real-I/O entries beside its packet, and exposes exact physical post/consume
  counts only through a source-private repository-test seam
- Windows association-preserve and replacement-registration fault injection
  both prove transactional TcpClient rollback and successful fresh reconnect

## 8. Lifecycle-Sensitive Modules
For lifecycle-sensitive modules, tests should include:
- remove-before-destroy
- callback-after-destroy prevention
- repeated close/error handling guard
- registration state consistency
- active-batch invalidation before pending-peer destruction
- current-Channel retirement under normal-plus-reserved queue saturation
- finite-limit rejection and accounting release after accepted connection close
- timeout-versus-success races for deadline-based admission
- an authentication-deadline population larger than the configured advance
  budget drains through bounded base-loop continuations with exact accounting
- a session-idle population larger than the configured advance budget expires
  without a player-index scan and preserves generation replacement
- bounded control-plane saturation and final-drain races
- normal-plus-reserved queue saturation while TcpConnection applies
  backpressure/write-interest before dropping optional notifications, followed
  by output-reservation and disconnecting-half-close convergence
- deterministic Windows `WSAENOBUFS` / `WSAECONNRESET` submit failures and a
  real `ERROR_OPERATION_ABORTED` cancellation completion, proving immediate
  error handling, no phantom pending operation, and single-shot close
- deterministic Windows write-chunk injection proves each physical `WSASend`
  is bounded to `ULONG`, a multi-segment queue preserves payload order, and one
  large segment advances its front offset across partial completions without a
  complete-suffix copy
- Windows segmented-write tests compare peak queued segment bytes with
  `pendingOutputBytes`, require exact zero after drain/close, and keep existing
  slow-peer, synchronous-failure, cancellation, and write-complete ordering
  contracts green
- hold the owner while a producer reserves output, then force close before
  executor dispatch. Check connection, loop, server and global balances before
  and after dispatch and after teardown. On Windows prove no new submission
  during completion drain or after a force request at partial completion
- deterministic Windows read-storage hooks prove zero allocation before first
  post, a 4 KiB submission/retention ceiling, reuse across multi-chunk input,
  and zero retained bytes only after pending-read cancellation is consumed.
  The Release connection benchmark must also accept a structured 10k idle
  profile so bytes-per-connection can be compared with the frozen baseline
- Connector owner-affinity rejection, callback re-entry, configured-backoff
  restart, and accepted/rejected facade-generation races, including two
  Accepted operations where the latest request supersedes an in-flight attempt
- hold peer EOF after direct client connection shutdown with retry disabled.
  Demand exactly one replacement for repeated accepted connects, none after
  a newer stop, and a fresh admission opportunity after QueueFull
- on a two-node base loop repeatedly fail zero-worker server initialization.
  Check exact node and budget restoration before retry, preserve the original
  exception, and verify stop after successful retry and partial worker rollback
- re-enter stop from initialization and admission observers, pause a worker
  just before publication, and destroy a server ahead of a queued mark.
  Verify stop result isolation, no late publication and owner final release
- cover worker authentication before, during and after base-loop revocation.
  Keep the concurrent case free of a submission-complete wait. Verify
  deferred destruction from a timeout observer. Require initial admission
  before checking EOF or connection reset, and reject unrelated read errors
- coalesce two authentication expirations with a one-entry advance budget.
  Extract the continuation alongside an earlier quit-and-destroy timer and
  check the batch size, single timeout notification and lifecycle cleanup.
  Extraction counts include cancelled entries. After quit, advance the clock
  past the driver period with no extra dispatch, then fire one control timer
- hand off an unready graceful observer before any base dispatch. Poll it
  without blocking inside worker quiescence. Require pending for explicit
  drain and ServerDestroyed for interruption, then check the final result
  and lifecycle-node release after destruction
- after destroying a draining server before or after quit, or escalating
  to immediate stop, advance the base timer queue beyond the drain deadline.
  Count actual dispatches and verify that an unrelated timer still fires
- AcceptEx and ConnectEx immediate-quit tests must first prove a real successful
  pending submission, then prove cancellation creates exactly one obligation;
  synchronous non-pending failures must create none
- Windows AcceptEx pool tests must prove default/configured finite depth,
  independent slot generations and socket ownership, distinct direct
  completion consumption with exact identities,
  replenishment before burst callbacks serialize the pool, callback `stop()`
  re-entry, generation-wide Retry after a deterministic synchronous submission
  failure, and delayed cancellation consumption
- after multi-slot stop/destroy plus immediate quit, fixed-pool slot, slot-owned
  socket, retained completion, and shutdown-obligation counts must all be zero;
  the test seam must also prove pool capacity never exceeds its configured
  bound
- TcpConnection explicit socket close and completion-drain terminal state,
  including first-close-reason-wins and native error preservation
- Linux TcpConnection close-callback re-entry with deterministic numeric-fd
  reuse, proving the old Channel was removed before close publication and a
  repeated connectDestroyed cannot erase the replacement registration
- TcpServer base and all worker queues saturated while one aggregate stop
  signal per worker converges through BaseReleased, worker ack, join, and
  future completion
- TcpServer selected-worker establishment with normal and reserved functor
  capacity saturated: no Accepted metric or connection callback, base
  map/load/admission and authentication deadline rollback to zero, accepted fd
  closes once, connectDestroyed plus final TcpConnection release occur on the
  worker, and a later healthy connection plus stop still converge
- TcpServer owner lifecycle-node capacity exhausted after establishment queue
  admission: accepted-socket accounting remains cumulative, connection and
  active-admission state roll back to zero without a connection callback, final
  release remains on the owner, and freeing capacity permits a healthy
  connection on the same server
- TcpServer injects a TcpConnection construction failure after every fallible
  member/callback setup step but before the connection Socket claims the fd;
  the hook observes no connection-side fd owner, the base guard closes the
  peer exactly once, no provisional/Accepted state escapes, and stop converges
- TcpClientControl admitted while the normal and reserved queues are full,
  latest-generation coalescing on the lifecycle lane, owner-loop execution,
  detach on destruction, and OwnerUnavailable from surviving handles
- TcpClient connected-fd receiver construction failure before socket claim:
  the local guard closes exactly once, active request is released before
  terminal notification, callback-reentrant reconnect is Accepted, and old
  Connector settlement cannot overwrite the replacement attempt
- TcpServer and TcpClient observers receive the exact immutable
  TcpConnectionCloseInfo published before removal/reconnect decisions
- SessionManager post admission is saturated and shutdown-raced with exact
  QueueFull/Shutdown/OwnerUnavailable and terminal callback assertions
- duplicate-login generation rollover is forced after command admission but
  before Logic handler/output, proving no stale business side effect
- Pipeline framing continuation, I/O-to-management, auth, logic output and
  endpoint dispatch rejection each converge to close
- consecutive Broadcast plans cannot bypass per-owner/global outstanding
  budgets; every reservation is released on queue rejection, endpoint terminal
  result and callback exception
- concurrent Broadcast reservations never overshoot owner task/byte or global
  byte limits; later-scope rejection rolls back earlier scopes, shutdown races
  choose one admission side, stable snapshots report peak/rejection evidence,
  and all scopes converge to zero
- hierarchical TCP output admission rejects at the exact connection, loop,
  server, or optional shared-global scope; concurrent reservations never
  overshoot, later-scope failure rolls back earlier scopes, hysteretic recovery
  reopens admission only at the configured threshold, and close/stop leaves
  every snapshot at zero
- Buffer and PacketFramer retained-capacity contracts cross the configured high
  target, remain untrimmed above the lower recovery threshold, preserve every
  unread/wrapped byte through trim, converge at or below the target, and reuse
  that capacity without per-small-read/frame retrimming
- fixed-storage retention contracts use the public process snapshot to prove
  shared read-pool/slab bytes remain zero, one IOCP Poller contributes one
  finite fixed batch workspace, one AcceptEx pool contributes slot bytes until
  its final shared lease is released, one connection contributes no bytes
  before the first read and at most 4 KiB afterward, category/total peaks are
  monotonic, and every current category returns to zero after teardown
- same-runner performance regression must validate one unrecorded warmup per
  revision and scenario, record three adjacent baseline/candidate pairs with
  alternating first-run order, and fail closed when pair role, peer commit,
  warmup count, order rule, raw sample, or sample hash metadata drifts
- performance runners decode stdout as strict UTF-8 evidence but preserve
  localized/non-UTF-8 stderr with byte escapes; a diagnostic decoder failure
  cannot replace the benchmark process's real nonzero result
- the HP0 hot-path cost ledger must run one unrecorded warmup followed by at
  least ten recorded samples for every preregistered scenario, preserve each
  raw child JSON document and SHA-256, and bind the ledger to one exact clean
  commit plus every executable hash
- `gamenet.hot_path_cost.v1` records a fixed key set for cycles, instructions,
  LLC load misses, allocations, copied bytes, syscalls, wakeups, generic posts,
  cross-domain handoffs, P50/P99/P999, maximum queue age, RSS, overload
  recovery, and shutdown convergence; an unavailable counter is `null` with a
  non-empty reason and must never be represented by a synthetic zero
- HP0 Linux observer tests distinguish actual zero from unavailable, failed
  and multiplexed events. Verify allocation deltas on main and worker
  threads and preserve exact child stdout and exit failure. Test doubles
  must reject the runner interface before launching a child or producing
  evidence. Check exact byte deltas for external copies and overlapping
  moves, reject invalid child reports and exercise per-event tracepoint
  discovery and permission failures.
- fixed-lab hot-path evidence is native Linux/epoll or native Windows/IOCP,
  uses a named self-hosted runner, fixed CPU affinity/frequency policy,
  Release build and compiler identity, and rejects WSL, dirty worktrees,
  missing preregistered scenarios, missing required counters, shortened loads,
  fewer than ten samples, or parameter drift; development evidence may retain
  those limitations but is never promotion eligible
- while HP0 fixed-lab evidence is incomplete, at most one HP1-HP8 runtime
  prototype may be labeled `EXPERIMENTAL-PRESTUDY`; it must be default-off,
  non-installed, non-exported, absent from the default production Core data
  path, public manifests, and release assets, and it cannot replace the current
  callback-and-mutex baseline
- an `EXPERIMENTAL-PRESTUDY` runtime prototype must name a deterministic test
  file before implementation and cover its owner, ownership/release,
  callback re-entry, cross-thread marshal, bounded admission, failure paths,
  shutdown settlement, and zero-residue obligations
- prestudy design and benchmark scaffolding may be prepared out of milestone
  order, but runtime tests must use real satisfied dependencies; a mock or
  synthetic downstream component cannot validate a composed HP7/HP8 claim
- prestudy measurements are development evidence only and cannot satisfy an
  HP milestone, dependency gate, fixed-lab baseline, 5%/3% promotion decision,
  default-path switch, installed API addition, version, or release decision
- after HP0 closes, a retained prestudy candidate must enter the formal HP
  slice and rerun its contracts and performance comparison against the fixed
  exact-commit baseline; no prestudy result is grandfathered into verification
- the active HP1 `EXPERIMENTAL-PRESTUDY` contract is
  `tests/contract/protocol/test_packet_framer_view.cpp`; it must use a real
  `Buffer` readable region and prove borrowed-view expiry discipline, explicit
  one-copy retain, zero owner-local allocations without retain, and zero post,
  wakeup, or handoff behavior by construction
- HP1 differential cases cover partial prefix/payload, sticky and empty frames,
  frame-count and frame-byte budgets, a valid frame followed by an oversized
  prefix with zero visitor side effects, sticky fault/reset, visitor exception,
  nested visit/reset rejection, exact `consumedBytes`, and randomized valid
  streams against legacy `PacketFramer::push()`
- the optional HP1 TCP receiver contract is linked into the existing HP1 test
  executable. It uses real loopback TCP and the connection's message Buffer to
  verify partial input, bounded continuation, retained payloads, typed stop,
  stop with a queued continuation, queue rejection, handler failure/overrun,
  protocol failure and reentrant connection/server close. Accepted continuations
  must retire and consumed plus explicitly discarded input must settle.

- the optional HP1 differential fuzzer compares each call's status, payloads,
  continuation, consumed frame bytes and remaining buffered-byte count against
  the installed framer under identical bounded options and input segmentation.
  It exercises arbitrary malformed bytes, generated valid streams, sticky
  faults and reset recovery on one owner thread using a real Buffer. Both fuzz
  and benchmark options must be enabled, and raw logs/corpus/crash artifacts
  are retained by the bounded Linux ASan/UBSan workflow.
- the HP1 benchmark is default-off, non-installed, non-exported, preserves the
  unchanged legacy callback-copy path, and reports raw checksums, payload/
  copied/retained byte accounting, iteration count, and elapsed time for both
  paths; its development output cannot satisfy the HP0 5%/3% promotion gate
- the active HP2 `EXPERIMENTAL-PRESTUDY` contracts are
  `tests/contract/runtime_model/test_spsc_mailbox.cpp` and
  `tests/contract/event_loop/test_event_loop_mailbox_source.cpp`; they use real
  producer/consumer threads and move-only HP1 OwnedPacket values rather than a
  model-only vector of copyable integers
- HP2 mailbox tests cover overflow-safe topology memory rejection, power-of-two
  capacity, in-place construction, QueueFull, FIFO wraparound, batch budgets,
  concurrent release/acquire publication, callback re-entry, visitor exception,
  stop versus producer, explicit cancellation, and exact
  `accepted == processed + cancelled` zero-residue settlement
- HP2 source tests deterministically place a producer before and after the
  consumer clears notification-pending, prove at most one physical notification
  per non-empty burst without lost wakeup, reject recursive drain, invalidate
  stale generations on detach/replacement, and distinguish QueueFull, Stopped,
  and OwnerUnavailable
- the HP2 benchmark preserves callback+mutex as baseline, records both mailbox
  directions, allocations, copied bytes, notifications, generic posts,
  handoffs, throughput, queue age and shutdown residue, and remains
  development-only until HP0 fixed-lab pairing
- the active HP3 `EXPERIMENTAL-PRESTUDY` contract is
  `tests/contract/io_engine/test_epoll_slot_dispatch.cpp`; it covers fixed
  capacity, packed index/generation identity, same-generation interest update,
  remove/reuse generation, stale/malformed/wakeup filtering, O(1) duplicate
  merge, batch limit, epoch wrap, exact cancellation and zero residue
- HP3 decode invokes no callback and performs no fd hash lookup. A deterministic
  active-batch case cancels and reuses a later target before dispatch, then
  proves `isCurrent` rejects the old notice and cannot reach the replacement
- HP3 foreign-thread mutation is rejected. Stop seals new registration and
  requires every borrowed target registration to cancel before terminal
  settlement; the prototype owns no real epoll fd or cross-thread wakeup
- the HP3 benchmark preserves the current fd-map plus linear-merge algorithm as
  baseline and reports native events, delivered unique notices, map lookups,
  merge probes, slot probes, stale/filtered counts, elapsed time and checksum;
  portable timing is development-only and cannot replace native Linux evidence
- the active HP4 `EXPERIMENTAL-PRESTUDY` contract is
  `tests/contract/tcp_connection/test_output_segment_chain.cpp`; it covers
  fixed capacity, owned/shared storage, non-concatenated views, 16-segment and
  64-KiB batches, direct-empty prepare, FIFO and partial completion across
  segment boundaries without suffix copy
- HP4 contract paths reject nested/in-flight prepare, invalid completion,
  foreign-owner mutation, capacity/stopped admission and cancellation during
  an in-flight batch; stop plus explicit discard must reconcile accepted bytes
  to completed plus discarded with zero residue
- an HP4 broadcast case shares one immutable payload across many owner-local
  chains, validates route generation before enqueue, reports stale/rejected
  targets, and proves no per-endpoint payload copy or shared-storage mutation
- the HP4 benchmark preserves per-endpoint header+payload concatenation as the
  baseline and reports copied bytes, allocation events, batch/views, elapsed
  time, checksum and zero residue. It performs no real socket syscall and
  cannot substitute for native segmented-write or broadcast integration tests
- the active HP5 `EXPERIMENTAL-PRESTUDY` contract is
  `tests/contract/tcp_connection/test_credit_lease.cpp`; it proves owner-only
  mutation, slot-generation reuse, typed connection/loop/server/global
  rejection, later-scope rollback, concurrent parent no-overshoot, idle-credit
  reuse/trim, cancel/retire/stop and exact zero-residue settlement
- the HP5 benchmark compares the current modeled four-scope per-message atomic
  chain with owner-local connection/loop accounting and batched server/global
  lease operations. It reports modeled atomic mutations, elapsed time,
  checksum, accepted/released/discarded bytes and residue; it cannot replace
  native TcpConnection, broadcast, capacity or fixed-lab evidence
- the active HP6-A `EXPERIMENTAL-PRESTUDY` contract is
  `tests/contract/event_loop/test_adaptive_phase_scheduler.cpp`; it covers
  option/owner/stopped rejection, count/time/deficit bounds, age boost,
  weighted saturated progress, minimum control/lifecycle service, poll-zero
  continuation, stop and zero residue
- the HP6 benchmark runs fixed-count and adaptive quota planners over identical
  finite synthetic work and reports completion/checksum equality, simulated
  total/max-round cost, first control/lifecycle latency, planner overhead,
  rounds and zero-poll continuations. Estimated cost cannot substitute for real
  EventLoop queue-age/P99/P999 evidence
- HP6-B pools and HP6-C hot/cold layout remain `SKIPPED-BY-EVIDENCE` until HP0
  identifies a qualifying allocation, cache-miss or bytes-per-connection hotspot
- HP8 build-profile governance is verified by
  `tests/cmake/test_build_governance_contract.py`: portable/native tuning must
  be explicit and mutually observable, PGO generate/use share one training
  build tree, sanitizer excludes PGO, benchmark instrumentation retains frame
  pointers, and all named presets parse through CMake
- HP8 backend promotion remains `DEFER` until clean exact-commit HP0 ledgers and
  a post-user-data-path epoll/IOCP/io_uring comparison exist. Build presets or
  deployment tuning alone are never backend promotion evidence
- the slow-broadcast-recovery capacity profile must use real TCP endpoints,
  hold reads during pressure, keep aggregate connection pending bytes within
  the configured connection hard-limit sum, keep dispatcher outstanding bytes
  within its global limit, account every terminal endpoint as accepted or one
  typed reason, reconcile EndpointOverloaded with the TCP rejecting scopes,
  and remain below the recovery threshold for a configured stable window
  before reporting recovery
- the scale-ready mixed capacity profile must recover slow clients through a
  fixed-size nonblocking reader pool with stable disjoint socket ownership;
  exact worker/assigned/closed counts must converge before teardown; candidate
  and dedicated runs must record the same reviewed finite server send-buffer
  request so Linux and Windows typed overload is independent of OS defaults;
  each healthy-probe batch must keep successfully connected sockets open until
  the cumulative server-accept count converges, then run exact echo/abortive
  close and wait for cumulative server-close convergence, so a client I/O
  deadline cannot make exact lifecycle accounting unreachable;
  retained-memory sampling must group connections by owner and enqueue exactly
  one owner-affine snapshot batch per loop so evidence collection does not
  starve the concurrent healthy probes;
  and 10k candidate versus 100k dedicated endpoint-attempt parameter drift
  must be rejected by structured evidence guards
- a production promotion artifact must revalidate retained raw capacity and
  endurance evidence rather than trusting a copied summary; candidate mode
  requires 10k plus 1h unless the project owner records an explicit candidate
  waiver, in which case the exact 10k pair is still required; release mode
  requires dedicated 100k plus same-SHA 1h/3h unless the owner records an
  explicit release waiver, in which case the exact dedicated 100k pair is still
  required; waiver artifacts must use status `waived`, and SHA, workflow run,
  rerun attempt, stage, profile, duration, hash, waiver approval, or source-
  inventory drift must fail closed
- a nonzero or invalid-JSON capacity-profile sample must retain its raw stdout
  under the run artifact; structured failures report the document error plus
  false checks, and stderr-only or toolchain-only evidence cannot support
  capacity remediation
- a capacity-profile success explicitly flushes and checks the complete stdout
  document before returning zero; a single stdio-buffer prefix is invalid
  evidence even when the child process otherwise reports success

## 9. AI-Specific Requirement
When generating code, generate tests in the same change set.
No public interface should be added without at least one direct contract assertion.

## 9.1 Change Gate Requirement
For core modules, the change description must name the specific test file that validates the behavior.
"covered by tests" is not sufficient.

For lifecycle-hub changes, the named minimum evidence is:
- `tests/contract/event_loop/test_event_loop_lifecycle_hub.cpp`
- `tests/integration/tcp/test_iocp_quit_completion_drain.cpp`
- `tests/integration/tcp/test_iocp_accept_connect_quit_completion_drain.cpp`
- `tests/contract/tcp_connection/test_tcp_connection_completion_drain.cpp`
- `tests/contract/tcp_server/test_tcp_server_saturation_shutdown.cpp`

Repository text guards may enforce presence/registration but cannot substitute
for executing these runtime contracts on Linux and Windows.

## 10. Forbidden
- test only happy path for lifecycle-heavy module
- treat coverage as substitute for contract quality
- no-thread test for cross-thread API

## 11. Production Endurance
- a normal CTest cycle must exercise every declared fault profile on Linux and
  Windows before a long-duration claim is eligible
- production duration evidence must come from one uninterrupted process with
  monotonic heartbeats, immutable commit identity, executable/log hashes, and
  independently observed wall time
- the child must remain alive until the supervisor acknowledges each heartbeat,
  so Linux RSS evidence is sampled from that exact live process after the
  corresponding cycle
- shortened smoke runs and combined shards are orchestration evidence only and
  cannot substitute for the fixed 1-hour or 3-hour gate
- an owner-approved candidate or release waiver is missing-evidence metadata,
  not a shortened substitute or a successful endurance result; it authorizes
  only its named promotion stage
# KCP-C1 verification boundary

The KCP engine, transport lifecycle and real UDP regressions live in
tests/unit/kcp/test_kcp_engine.cpp, tests/contract/kcp/test_kcp_transport.cpp and
tests/integration/kcp/test_kcp_reliable.cpp. Independent peers compile the pinned
unchanged upstream and do not link GameNet. Protocol and session fuzz each run
at least 20k bounded cases with budget/settlement oracles. Windows/Linux,
sanitizers, package ON/OFF isolation and existing optional regressions are required.
KCP contracts force UDP-first and KCP-first idle expiry plus explicit close before
UDP idle, and verify IdleTimeout/first-reason preservation and exact settlement.
The timer contract verifies owner cleanup of queued and already-extracted timers
after quit, including capture-destructor reentry without leaked cancellation
permission. Source-private closure-lifetime witnesses are not installed and
must expire before stopped as well as after wrapper release. Ready ticks after
quit retain GoingAway/Cancelled, never SchedulingRejected/TransportError.
Message and ACK completion callbacks additionally force owner/foreign stop/quit,
final-wrapper release and exceptions at an expired send deadline. Remaining
unacknowledged sends cancel, committed ACKs survive, and explicit close keeps
its first reason. The Core timer contract forces foreign add cancellation and
quit/retirement before owner insertion, including extracted normal batches,
repeating timers, capture-destructor reentry, bounded rejection and capacity reuse.
