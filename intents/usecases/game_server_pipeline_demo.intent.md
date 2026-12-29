---
status: active
target: gamenet_game_server_pipeline_demo
migration_source: mini_trantor
promote_gate: none
artifact_kind: example
migration_mode: redesign
source_commit: 3eba368475a68f677aae920d4f299b155db23d57
source_paths: mini/game/GameServerPipeline.h;mini/game/GameServerPipeline.cc
---

# Use Case Intent: Game Server Pipeline Demo

## Intent

The first Phase 4 integration proves the complete composition without creating
an installed all-in-one framework class or allowing upper layers into core.

## Flow

`TCP bytes -> PacketFramer -> AUTH session admission -> GameCommandQueue ->
LogicLoop handler -> framed response -> TransportEndpoint`.

The demo protocol uses `AUTH <player-id>` for the first payload, replies with
`AUTH_OK`, and maps later payloads to `RESP <payload>`. These strings are example
semantics, not protocol-library responsibilities.

## Threading And Ownership

- Each TCP connection owner loop owns its `PacketFramer` through loop-owned
  connection context. It moves completed payload values to one management loop;
  no framer or input buffer crosses threads.
- The management loop owns authentication state, pending-auth frames, sessions,
  and the connection/session index. Disconnect removes that state before any
  later authentication callback can revive it.
- Every I/O-to-management, authentication, logic-output-to-management, endpoint
  send, and endpoint close handoff returns or consumes an explicit
  `DispatchResult`. QueueFull/Shutdown/OwnerUnavailable never leave a connection
  in its previous live state: the originating owner requests terminal close
  through the endpoint's control-safe close path.
- `LogicLoop` may use the management loop for the minimal configuration or a
  distinct caller-owned logic loop. Startup/stop coordination executes on that
  owner; command submit is thread-safe and outputs marshal back to management.
  A distinct borrowed logic loop must already be running before Pipeline
  construction and must remain alive and accepting until Pipeline `stop()` and
  destruction have completed on the management loop. The caller stops or
  destroys that EventLoop only after releasing the Pipeline.
- Each connection has explicit `Unauthenticated -> Authenticating -> Online ->
  Closing` state. The first valid AUTH moves to Authenticating before work is
  posted; a second AUTH in that state is a protocol error.
- Non-AUTH frames received while Authenticating are retained in arrival order
  under configured frame/byte hard limits. Success drains them after AUTH_OK;
  rejection, disconnect, overflow, or stop discards them.
- A delayed-auth TimerId is owned by the management-side connection state.
  Disconnect, close, overflow, and stop cancel it before releasing that state;
  the callback captures only revocable Pipeline state plus value identifiers,
  not an endpoint whose lifetime would be extended until the delay expires.
- The example option selects SessionManager's duplicate-login policy so both
  successful replacement and deterministic authentication rejection remain
  testable without introducing an account/authentication service.
- Session callbacks and management-side logic output callbacks may re-enter the
  composition; no queue lock is held.
- Output is always queued to the endpoint owner loop before `send`.
- Each online connection stores the exact immutable SessionBinding returned by
  authentication. Commands carry that generation; LogicLoop validates it before
  handler and output, and management validates it again before endpoint send.
  Replacement observed at handler entry suppresses queued commands. A handler
  already running may finish and must preserve the binding on its result.
- The optional example-only stage observer runs on the observed stage thread;
  callers must synchronize shared observer state and must not block another loop.
- Worker callbacks use independent executor/state values and only dereference
  Pipeline on management after checking a shared callback state whose atomic
  `alive` bit is independent of the state object's lifetime. Holding a strong
  callback-state reference never extends permission to execute after revocation;
  every cross-loop callback rechecks `alive` immediately before Pipeline access,
  observer invocation, transport send, or transport close.
- `stopGracefully()` is one-shot and returns the Core shared completion future.
  It atomically closes upper-layer connection/auth/command admission, cancels
  queued example management/logic work, then delegates connection-output drain
  and worker cleanup to `TcpServer::stopGracefully()`. Explicit drain and
  force results follow Core cleanup. ServerDestroyed can precede worker
  join. Keep dependencies alive through destruction and do not block the
  management or worker loops. Deadline expiry escalates through the Core forced result.
  Compatibility `stop()` requests an immediate zero-deadline completion without
  blocking the management loop. The example has cancellation semantics for
  queued application work; a production coordinator that drains application
  work before transport shutdown remains intentionally deferred.
- Stop may be requested synchronously by the Logic-stage
  observer when management and logic share one loop. It first atomically revokes
  cross-loop admission, stops LogicLoop on its owner, clears management state,
  and initiates server connection close. If stop re-enters from the current
  LogicLoop tick, ownership of the stopped LogicLoop is retired on its owner and
  destruction is deferred until that tick has returned. Distinct-loop stop still
  synchronously performs stop/destruction on the logic owner. If a distinct-loop
  logic callback is active, management-side `stop()` waits until that callback
  returns; callback revocation prevents its remaining output side effects.
- Endpoint sends require the callback state to remain live after any observer
  returns, so queued or observer-blocked output is canceled once stop revokes it.
- Construction configures `TcpServer` admission, connection backpressure and
  callback-exception policy before start. Successful authentication must call
  `tryMarkConnectionAuthenticated()` and treat rejection as terminal.

## Scope

- `GameServerPipeline` remains in `examples/game_server_pipeline_demo` and is
  neither installed nor exported.
- The demo does not define account auth, message headers/codecs, player business
  state, HTTP/RPC, UDP/KCP, or a production shutdown coordinator.

## GW installed consumer verification intent

The [gateway acceptance matrix](../../docs/development/gw0-gateway-lifecycle.md)
defines a separate installed-package test of these handoffs. GW0 records the
design and hardens the stop regressions. The GW1 consumer must build from
the installation alone and exercise real TCP with two worker owners, one
management loop and a distinct logic loop. It must not link this example,
access private test hooks, or add a dependency to Core.

- Carry owned frames and immutable bindings across loops. Preserve the
  original target and recheck the binding on the sending owner for each
  bound reply and broadcast. This last unicast check is a consumer requirement.
- Record queue admission, handler execution, send result and peer receipt
  separately. Prove revocation with controlled ordering and positive progress
  on an unaffected connection. Never infer a drop from silence alone.
- Close admission before teardown. Reconcile pending commands, committed
  work, broadcast reservations and connection output independently. The
  network stop future cannot establish completion of the other layers.

The standalone `tests/cmake/gateway_install_consumer` normally isolates each
scenario in its own process. GW1-01 checks actual connection owners and command execution on a
fourth thread. GW1-02 synchronizes partial prefix and payload observations,
forces a bounded multi-frame push and checks both reply and broadcast streams.
GW1-03 delays binding without blocking a loop, replays completion after
disconnect and each pending limit, then releases a healthy attempt. GW1-04
drives session time explicitly through the public clock parameters while
commands and endpoint closure use real TCP. All four close with cooperative
peers, an observed Drained result and zero pending work.

GW2-01 replaces a live transport after admission and observes the old TCP
disconnect on management before resuming logic. GW2-02 moves replacement to
handler execution, management receipt and the queued endpoint reply. At each
handoff, validate the captured binding without rerouting by player name.
GW2-03 revokes one target after routing or after dispatch admission. Account
for the original target exactly once, check all reservations before reuse and
prove both players can receive a new broadcast. Already accepted TCP bytes
are outside the cancellation boundary.

GW3 keeps the same installed package and separates connection pressure,
logic queue admission, broadcast reservations and ordinary executor admission.
Observe a paused connection on its network owner before and after unrelated
traffic on another owner. Bound output at all four scopes and prove recovery
with exact peer bytes. Exercise logic count, aggregate bytes and single payload
limits separately. A rejected submission has no handler or output. Close the
affected transport on a critical handoff failure via requestClose and reconcile
its session on management, including a rejected offline post. Accepted session
posts still owe exactly one terminal result. A failed broadcast target has one
drop reason and must return every partial reservation before reuse.

GW4 seals gateway admission before network drain. A reply still on management
is application work. A superseded reply must be discarded on its original
binding even when shutdown starts under read pressure. Retire a delayed
offline notification by the original transport before clearing the session
indexes. It must leave the replacement binding intact. A frame already
accepted by TCP must drain to a cooperative peer before EOF. A slow peer
with an open write side can instead cause timeout or immediate escalation.
Join repeated observers to the same network result. Settle the logic batch,
queue discard, session indexes and broadcast targets independently.
Callbacks may initiate stop, but defer destruction to a later management
turn. For an interrupted drain retain external witnesses until the destructor
returns and management has processed its own remaining cleanup.

GW5 also exercises complete cycles in one process per platform. Only the
external coordinator advances the cycle after all scenario owners retire.
Recreate fixtures and restart peer ordinals at each scenario boundary.
Keep peer receipts independent of send admission and identify them by
cycle, scenario, peer and sequence. Match each binding to its original
transport and generation through cancellation or completion. Reject an
incomplete cycle even if the requested duration has elapsed.

## Continuous online lifetime (OL0)

The [online matrix](../../docs/development/ol0-online-lifecycle.md) extends
installed consumer verification only. Keep GW's isolated cases. Before stop,
let temporary peers retire while the same server and both workers still serve
the remaining bindings. At a coordinated quiet point check both indexes,
actual live connections, retired weak references, timer captures, completed
commands, broadcast reservations and output scopes. Continue on the same
binding after the check. An empty online set still admits the next player.
After drain, independently check zero live resources and worker exit.

Use binding rejection, idle expiry and a dispatched replacement as short
regressions. Continuous runs must bound the observer's own state,
retain one instance and distinguish per-window survivors from lifetime totals.
Neither these checkpoints nor GW5 restarts qualify as continuous online runs.

## Single-instance installed consumer (OL1)

Keep one server, management loop, logic loop, two worker loops and two
distinct live TCP bindings throughout the measured interval. Each window
uses the real steady clock, checks idle expiry before refreshing activity,
exchanges an explicit heartbeat and a numbered request per resident, then
sends one numbered broadcast to both. Check receipt on each original socket.
Reject loss of service, changed owner or binding, and re-creation of peers.
After settlement retire per-window evidence before admitting more work.
Only the external coordinator sleeps or waits. Drain once after the last
complete window. This is an uninstalled consumer, not a runtime API.

## Persistent gateway with temporary players (OL2)

Keep the OL1 residents on the same server and workers. Hold one executing
guest command across A to B to C. Capture the original binding before each
replacement. Defer only the application offline notifications from actual
disconnects. Apply B then A after C is current. Neither may revoke C or
receive a reply for the obsolete command. Verify one stale output cancellation
and successful traffic on C and both original resident sockets.

Exercise real idle expiration while residents remain active, orderly peer
exit and an abortive close after a new login under the same name. Reconcile
every accepted transport and every generation separately before discarding
the bounded temporary witnesses. Count only fully retired temporary sockets
and successful Rebound results. See the [OL2 protocol](../../docs/development/ol2-session-churn.md).

## Persistent overload and recovery (OL3)

Keep the same installed consumer, two resident bindings, queue limits and
dispatcher for repeated pressure cycles. Confirm the slow socket is paused
on its actual owner before and after healthy traffic on both workers. Fill
the logic queue by count and bytes separately. Deliver a committed resident
reply with the queue still full and reject only the excess producer. Verify
one partial two-owner broadcast, the failed reservation rollback, continued
delivery on the other owner and successful reuse. Interleave bounded idle
expiration batches with resident round trips. Require original wire receipts,
an explicit rejection reason, recovery and an OL0 quiet point in each phase.
See the [OL3 cases](../../docs/development/ol3-overload-isolation.md).

## Resource convergence of the installed consumer (OL4)

Reuse the OL3 workload with fixed-width wire identifiers. Register platform,
Release binary digest, sample cadence, absolute ceilings, quiet allowances
and drift tests before calibration. Freeze independent same-build quiet
baselines before spawning the measured process. Warm it up separately.
Compare only equivalent phases with the original resident bindings alive.

Sample the child process externally. The coordinator may hold a phase
boundary until sampling completes. No loop waits for telemetry. Management
publishes value-only counters for live work, reservations, output and test
observer storage. Distinguish current usage, per-phase maxima, cumulative
peaks and post-drain process footprint. Missing observations, workload drift,
excessive residuals and sustained growth fail the [OL4 gate](../../docs/development/ol4-resource-stability.md).

## Single-instance mixed endurance (OL5)

Keep eight original residents on two network owners. Admit 32 simultaneous
temporary players, sustain resident progress under slow-reader pressure,
then exercise a reset and two successive replacements. Retire all temporary
transports before the eight-way resident broadcast. Repeat without resetting
the server, counters or identities. End only after the final quiet barrier.
For the invariant numbered response reuse one immutable encoded wire frame.
Keep actual command processing, individual TCP sends, pressure, recovery
and all peer-side byte comparisons. OL3/OL4 still construct each response.

For OL5.1, compare committed private pages and observed thread lifetimes
at matching barriers in a separate Windows diagnostic process. Allow the
installed consumer to reuse bounded ordinary allocation storage during
the temporary join burst. Keep storage visible in process totals, check
live slot and requested byte counts after warm-up, and release all slots
and backing memory before the terminal observation. Preserve OL5 gates.

## Output allocation attribution (OL4.1)

Compare single-instance Windows runs with identical frames, bindings, counts,
limits, two warm-ups and five phases per cycle. Change only the grouping of
bulk output on the network owner. Keep multiple submissions, a paused reader,
both healthy exchanges under pressure and byte-for-byte checking at the peer.
Reconcile large allocation and release counts with committed and resident
pages from the same process at the same boundaries. No heap purge or working
set trim. Diagnostic builds cannot substitute for clean installed Release
runs against the original OL4 policy on Windows and Linux. For the small
inbound isolation workload, bound the Windows receive allocation to one
KiB per connection using the existing input limit. Verify the actual
transport peak on the connection owner. Keep all output budgets unchanged.

## Client recovery verification (CR0)

The [recovery matrix](../../docs/development/cr0-client-recovery.md) keeps
GW and OL in the same independent installed consumer. CR0 verifies transport
contracts and replays the existing gateway cases. On management, inject a
late heartbeat for the replaced transport at a distinguishable time. Check
its rejection and the survivor's unchanged activity across old offline work.
Starting in CR1, use a real
TcpClient on a distinct owner. Allocate a fresh epoch and decoder per
connection. Allow business traffic only after that connection's binding
acknowledgement. Match each client receipt to its original request and the
management-side binding, including the gateway instance. Settle disconnect,
timeout, revocation and stop exactly once. Never replay an ambiguous request
implicitly. Neither Core nor the wire acquires application recovery policy.

## CR1 installed TcpClient round trip

Use the [CR1 contract](../../docs/development/cr1-tcp-client-gateway.md).
Run the same installed consumer in a dedicated process with one additional
client loop. Two TcpClients must reach different server workers, acknowledge
their own JOIN, then each receive an echoed heartbeat, an individually
numbered reply and the same two-target broadcast. Keep a single bounded
expectation per transport. Reconcile actual frame bytes with both the local
connection epoch and the management binding. No implicit ordering between
workers. A receipt alone cannot establish completion of a write or broadcast.

After the final online checkpoint, both clients initiate graceful disconnect.
Observe both ends close, retire the client objects on their own loop, verify
zero online before stop, then drain the empty active set. Keep the original
23 GW cases and OL modes intact. CR1 never retries or replaces a connection.
The [standalone consumer driver](../../tools/run_gateway_consumer.py) runs
the client scenario and its replay controls in the installed-package jobs.
The [CR1 test map](../../docs/development/cr1-tcp-client-gateway.md#验证入口)
lists these independent checks separately from the demo's CTest cases.

## CR2 interrupted client recovery

Follow the [CR2 contract](../../docs/development/cr2-client-recovery.md).
Keep the same gateway and one direct healthy TcpClient online. Relay the
other real client's bytes over a controllable loopback hop. Interrupt an
actual reply after its length prefix has started. Retire each old request
once, never replay it and require a fresh JOIN and numbered receipt on each
replacement. Demonstrate a failed automatic attempt before restoring the
listener. With retry disabled require an explicit request after terminal
failure. Stop both in backoff and during a pending replacement. Check for
resurrection with a live listener, client owner barriers and healthy traffic.
Keep fault injection, evidence and recovery policy inside the consumer.

## CR3 session replacement and late delivery

The [CR3 contract](../../docs/development/cr3-session-isolation.md) drives
real installed TcpClients through two consecutive takeovers, same-endpoint
authentication and login after offline. Use one gateway. Keep a different
player online. Revoke the old consumer's recovery authority before transfer.
The same endpoint can remain live after its binding changes. Check the
original generation when consuming delayed work, including heartbeat,
offline, decoded replies and timeouts. Reused sequences must still select
the right original request. Require actual old work, explicit settlement
at each boundary and successful new traffic. No installed protocol change.

## CR4 coordinated reconnect and resident isolation

Use the [CR4 contract](../../docs/development/cr4-reconnect-isolation.md)
in the same installed gateway. Reconnect previously retired TcpClients in
one explicit grant on C. Keep one original resident on each worker through
two pressure cycles. Hold a separate real client at high water while six
logins are pending, the queue fills by count and bytes, and two successive
takeovers occur. Use a bounded loopback relay for the slow client's
receive window. Both residents must receive admitted work before relief.
Reject excess work once, require a fresh login for the next request and
prove recovery before repeating. No library retry or scheduling policy change.

## CR5 gateway restart and concurrent exit

Follow the [CR5 contract](../../docs/development/cr5-gateway-restart.md).
Retire the entire original gateway before rebinding the same address.
Exercise outstanding login, reply, connect and retry with repeated external
stop and owner quit. Reuse the original clients only on fresh application
authority. Even identical player, binding numbers, request and bytes must
not let a previous instance mutate the new session or spend its reply.
Account separately for server drain, client close, revoked application
work and loop retirement. Keep policy in the installed consumer.

## CR6 continuous mixed acceptance

Apply the [CR6 contract](../../docs/development/cr6-client-endurance.md)
to one installed Release process per backend. Keep an independent gateway
and its two original TcpClients online during all five recovery scenarios,
including the scheduled same-address restart. Prove repeated progress on
both original bindings, complete terminal accounting and bounded retention
at matching checkpoints. Require a full measured hour on two clocks and
50 separate short rounds. Reject corrupted evidence even with fresh hashes.

## CR6.1 resource attribution

Preserve the failed CR6 evidence. Compare the same checkpoints with
independent diagnostics for private pages, thread lifetimes, heap mappings
and actual allocations returned. Any reuse belongs to the installed
application. Count its full cost, keep real byte comparisons, and retain
the [original workload and gates](../../docs/development/cr61-resource-attribution.md).

## CR6.2 Windows thread origin and independent stability run

Separate temporary application owners from other process threads. Compare
lifetimes with calibrated start routines, independently of the thread count,
and relate private bytes to page transitions at matching checkpoints.
Retain unknowns. Preserve the original [qualification and diagnostic boundaries](../../docs/development/cr62-windows-origins.md).

## CR6.3 Linux mixed TSan RSS

Distinguish the installed consumer's resident stage mappings from TSan
shadow and other process RSS during both CR4 waves. Compare the same
work before and after removing redundant expectations. Keep actual relay
bytes, incremental wire checks and full decoded-frame verification.
Apply the [unchanged recovery gates](../../docs/development/cr63-tsan-rss.md)
to new independent builds. Never discount instrumentation or discard a peak.

## Verification

- `tests/integration/game_pipeline/test_game_server_pipeline.cpp` verifies real
  TCP connect, segmented authentication, sticky command frames, logic responses,
  and disconnect session cleanup.
- `tests/integration/game_pipeline/test_game_server_pipeline_auth_state.cpp`
  uses example-only friend seams to prove a 130-frame I/O result is delivered
  as deferred owner-loop batches of 64/64/2 without reordering and to inject
  AUTH plus command in one exact `onFrames` batch. It separately observes
  distinct I/O, management, logic, and endpoint stages across three physical
  loops, and verifies duplicate-player rejection discards queued pre-auth
  commands.
- `tests/integration/game_pipeline/test_game_server_pipeline_shutdown.cpp`
  verifies stop with a delayed-auth TimerId pending, holds an active worker I/O
  callback across Pipeline member teardown, synchronously stops from the
  Logic-stage observer without destroying the active tick, deterministically
  holds a distinct-loop Logic callback while management-side stop queues owner
  teardown and waits for the callback to return, cancels an endpoint send whose
  observer spans revocation, and verifies one-shot start. The delayed-auth seam
  proves both TimerId removal and immediate release of the timer-owned attempt.
  Shutdown convergence is cancellation-based rather than a completion future
  for every transport close.
- `tests/integration/game_pipeline/test_game_server_pipeline_handoff.cpp`
  verifies worker-I/O handoff, disconnect-before-auth completion, repeated AUTH
  rejection, independent pending-auth frame-count and byte-budget overflow, and
  session cleanup.
- `tests/integration/game_pipeline/test_game_server_pipeline_saturation.cpp`
  saturates each physical handoff independently and proves continuation,
  I/O-to-management, authentication-to-session, command-to-logic,
  logic-output-to-management, and output-to-endpoint dispatch rejection all
  close rather than strand a state. It separately proves an admitted endpoint
  send that reports overload also converges to close.
- `tests/integration/game_pipeline/test_game_server_pipeline_binding_generation.cpp`
  covers duplicate replacement with an admitted old command, stale output,
  stale disconnect and generation rollover before handler side effects.
- `tests/integration/game_pipeline/test_game_server_pipeline_idle_heartbeat.cpp`
  keeps a real TCP session alive beyond its idle deadline with application
  commands, then proves the same session is closed and removed after activity
  stops.
- `tests/integration/game_pipeline/test_game_server_pipeline_shutdown.cpp`
  additionally covers pending auth/command/output during graceful stop and
  observes completion only after Core worker cleanup.

## Migration Provenance

- Source baseline: `mini_trantor@3eba368475a68f677aae920d4f299b155db23d57`.
- Kept invariants: TCP-to-framer-to-session-to-logic-to-endpoint composition,
  owner-loop handoff, and disconnect cleanup.
- Deferred from the source design: production auth, multi-protocol adapters,
  business state, and a formal installed Pipeline library remain out of scope.
- Dropped behavior: none; explicit authentication transitions and callback
  lifetime revocation are restored in the example hardening contract.
