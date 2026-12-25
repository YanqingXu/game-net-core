---
status: active
target: GameNet::core
migration_source: mini_trantor
promote_gate: none
---

# Module Intent: TcpServer

## 1. Intent
TcpServer coordinates accept, worker-loop selection, and connection bookkeeping.
It is the lifecycle boundary between listening infrastructure and per-connection objects.

---

## 2. Responsibilities
- own Acceptor and EventLoopThreadPool collaboration
- expose the bounded Windows AcceptEx pre-post depth before start while leaving
  global/per-peer admission at the existing accepted-fd policy point
- create TcpConnection on chosen loop
- maintain connection map on base loop thread
- optionally install per-connection backpressure thresholds for accepted connections
- own one server output-memory budget and one budget per selected connection
  loop, and optionally join a caller-owned process/global budget shared by
  multiple servers
- expose the Acceptor runtime-error policy and apply its Retry/Stop decision to
  accepted-socket setup failures before connection ownership is established
- install one diagnostic callback-exception observer on every accepted
  connection while keeping the fixed per-connection isolation policy
- optionally enforce finite global/per-peer connection counts and a bounded
  per-peer fixed-window connection-attempt rate before constructing TcpConnection
- optionally require accepted connections to be explicitly marked authenticated
  before a base-loop-owned deadline closes them
- expose cumulative admission counters and base-loop decision metrics without
  retaining an unbounded set of peer addresses
- remove connections safely during close/shutdown
- orchestrate ordered shutdown via stop()
- expose completion-aware graceful stop with bounded drain time and explicit
  drained/forced terminal results
- register one aggregate stop participant per worker loop so queue saturation
  admits at most O(worker-count) stop-control signals rather than one queued
  teardown task per connection
- coordinate the cross-loop release protocol
  `worker cleanup -> base bookkeeping -> BaseReleased -> worker ack -> join`
- propagate each connection's structured close result to server observers and
  admission/stop accounting

---

## 3. Non-Responsibilities
- does not perform per-connection I/O itself
- does not own worker EventLoop objects directly beyond thread-pool coordination
- does not process application protocol payloads
- does not authenticate credentials or define account, ban-list, or protocol
  semantics; it only provides the transport admission/deadline mechanism
- does not create one listener/Acceptor per worker loop; the active topology
  keeps one base-loop Acceptor and hands established sockets to selected loops

---

## 4. Core Invariants
- base loop owns connection map mutation
- close/remove path must not dereference a destroyed TcpServer
- before publishing a connection, its owner reserves one retirement entry.
  A terminal close retires the Channel and lifecycle node on that owner,
  then notifies the base through an existing lifecycle source. The base
  releases the matching map, load, admission and deadline exactly once.
  The worker releases the retirement reference after base acknowledgement.
  Neither direction depends on ordinary or reserved functor capacity
- destruction on the base loop revokes server access and releases base
  bookkeeping before requesting owner teardown. A queued establishment
  that observes retirement rolls back without publishing a connection.
  Worker completion requires no further base dispatch. The base must never
  wait on its own loop for a pending IOCP completion
- if aggregate stop wins before owner establishment, that task retires the
  provisional connection on its owner and acknowledges the same generation.
  Accepted stays cumulative and no connected/disconnected pair is published
- connection creation and removal remain explicit and loop-safe
- backpressure configuration must not mutate worker-loop Channel state directly from base loop code
- output-memory options are immutable after start. Budget identities are
  installed before `connectEstablished()` and the send hot path uses only
  atomics; low-frequency aggregate snapshots may synchronize budget-container
  observation but never connection I/O
- shutdown should detach callbacks before asynchronous teardown continues
- stop() during active write must let connection-owner close/cancel ordering
  drain pending operations before connection destruction
- Drained, ForcedAfterTimeout and ForcedByImmediateStop are published only
  after final connection teardown and worker-loop join. Escalation is single-shot
- admission options are immutable after start and default to disabled so
  existing servers preserve unlimited/admitted behavior
- every callback, policy, thread-pool, admission, backpressure, output-memory,
  and AcceptEx-depth setter is base-loop-only and immutable after start; wrong-
  thread and late calls fail before mutation
- AcceptEx pre-post depth is immutable after start; increasing transport-level
  accept concurrency does not bypass base-loop admission or transfer accepted-
  fd ownership before the existing admission decision
- worker-loop selection policy is immutable after start; consistent-hash uses
  the normalized peer address as its explicit affinity key
- EventLoopThreadPool active-connection load is committed with base-map
  insertion and released exactly once with every base-map erase/move path
- every admission rejection happens while TcpServer still uniquely owns the
  accepted fd, which is then closed exactly once without creating TcpConnection
- active-per-peer counts, fixed-window rate buckets, and the bucketed
  authentication-deadline index are mutated only by the base loop and converge
  on removal/stop
- all unauthenticated connections share one periodic deadline driver; one
  advance extracts at most the configured timeout budget and ready remainder
  is continued without waiting a full driver interval
- the peer rate table has an explicit finite capacity; an unseen peer is
  rejected rather than allowing abuse tracking itself to grow without bound
- pool startup owns its new per-loop budgets and stop participants until
  initialization succeeds. On failure, propagate the original exception after
  pool rollback and remove the zero-worker registration from the surviving
  base loop. Preserve the server's own stop source and unrelated registrations
- failed initialization permits another `start()` on the same server. An
  AlreadyStopped result observed between attempts stays valid for its callers
  and cannot satisfy a subsequent successful start's stop operation
- stop requested inside thread initialization waits for startup resolution.
  Successful startup processes it before listening. Failed startup settles
  graceful observers as AlreadyStopped after pool rollback, without arming
  a stop generation against provisional participants
- aggregate stop and destruction revoke unpublished establishment through
  the same gate as authentication expiry. A worker already registering its
  Channel must still win publication before it can report a connection
- the base releases provisional connection and rollback references before
  Accepted observers run. Queued authentication marks carry only identity.
  No admission observer may pin the worker's final connection reference
  across re-entrant removal or shutdown
- each worker aggregate has one stop generation; repeated immediate/graceful
  requests coalesce and stale generations cannot affect a restarted server
- worker cleanup never waits synchronously for the base loop; it signals one
  base lifecycle node after its generation becomes locally quiet
- base bookkeeping erases/releases every matching connection before publishing
  `BaseReleased(generation)` to that worker
- a worker ack is published only after it observes BaseReleased, removes all
  server-owned Channels/callback links for the generation, and can no longer
  call the base TcpServer
- explicit stop starts thread-pool quit/join after every participating
  worker has acked. It publishes the aggregate result after join
- destruction publishes ServerDestroyed to existing pending observers before
  joining workers. This signal cannot authorize releasing worker dependencies.
  A completed result is never overwritten. After base release the worker's
  committed retirement and completion obligations drain during quit before
  join returns, without a further base handshake
- destruction seals stop admission before invoking teardown callbacks.
  Re-entry during the destructor cannot replace retirement with a force
  command. A first graceful observer then receives ServerDestroyed and a
  reentrant authentication request returns OwnerUnavailable. Callers
  must never access the server after destruction returns
- server callbacks may request stop. They must not destroy the server
  inline, including by dropping its last owner. A base-loop observer
  that needs destruction schedules it on a later base-loop turn after
  the callback stack has unwound. Do not wait on the base for a stop
  result that requires base-loop progress
- workers drop connection references outside the participant mutex before
  publishing their final acknowledgement. Context destruction can re-enter
  a live server's stop APIs
- enabling the listen socket's reuse-port option does not imply per-worker
  accept ownership. A topology change requires Linux/epoll churn evidence that
  isolates base-loop ready-backlog drain as the bottleneck, plus new listener,
  admission, stop, and exact-once fd-ownership contracts
- normal and reserved pending-functor saturation cannot turn a committed
  graceful/immediate stop into SchedulingFailed; only pre-commit
  OwnerUnavailable/Shutdown can reject the request, with a defined terminal
  result and no partially-started stop
- accepted-connection establishment is a four-stage transaction:
  `base owns fd -> base provisional bookkeeping -> worker queue admission ->
  owner establishment`. The base-map insertion, selector-load increment, peer
  admission state, and authentication deadline are provisional until worker
  queue admission returns Accepted; the cumulative Accepted counter and metric
  are published only after that result and retain their accepted-socket meaning
  if later owner setup fails. Queue rejection rolls every provisional scope
  back exactly once and publishes neither Accepted nor a connection callback
- before constructing a worker-owned TcpConnection on the base loop, TcpServer
  allocates and links one rollback record while the raw-fd Socket guard is
  still active, then commits its allocation-free worker lifecycle signal. The
  per-worker record registry is bounded by that loop's normal functor capacity;
  exhaustion therefore rejects before construction. Queue admission moves a
  committed record to `AwaitingOwnerEstablishment`; the owner disarms it only
  after connectEstablished returns. Queue/setup rejection closes and releases
  the unestablished connection on its owner loop. If owner establishment
  throws, the owner first runs connectDestroyed, then signals the base lifecycle
  node to roll back map/load/admission state; the worker record retains the
  final reference until that base rollback is acknowledged and releases it on
  the owner loop. The lifecycle handshake is cleanup-only and may never execute
  connectEstablished or user work
- an accepted fd remains in the base-loop Socket guard until TcpConnection
  construction succeeds. Every fallible member/callback setup step completes
  before the connection's Socket claims the fd; a deterministic construction-
  failure hook must therefore still observe only the base guard as owner.
  Construction/allocation failure closes that guard exactly once. After the
  final non-throwing claim, the base guard is released before any later
  fallible bookkeeping, and no failure path may release the final
  TcpConnection owner on the base loop

---

## 5. Threading Rules
- newConnection and releaseClosedConnectionsInLoop run on the base loop
- accept-error policy callbacks run on the base loop thread
- connectEstablished/connectDestroyed run on owning connection loop
- output reservation may originate on any sender thread; it mutates only
  atomic accounting in the connection's immutable budget chain. Budget
  construction, loop association, and connection injection are setup-time
  base/owner-loop work
- cross-loop handoff happens only through EventLoop scheduling APIs
- worker establishment is submitted through typed, capacity-aware normal
  queue admission. QueueFull, Shutdown, and OwnerUnavailable are observed on
  the base loop; none may be converted into an off-owner cleanup task or a
  silent drop
- the worker lifecycle lane may retain only the pre-armed rollback obligation
  for an unestablished connection. Its callback runs on the selected owner
  loop and either disarms without touching the connection after Accepted
  normal admission or calls connectDestroyed before releasing the rejected
  connection
- graceful-stop requests may originate on any thread but orchestration and
  connection-map decisions run on the base loop
- cross-thread stop admission uses the base loop lifecycle hub; per-worker
  aggregation uses each worker's lifecycle hub
- authentication completion may originate on a connection worker loop; the
  request is marshaled to the base loop before deadline state is mutated and
  returns typed `PostResult` admission so QueueFull, Shutdown, and
  OwnerUnavailable remain distinguishable
- destruction and the worker's weak lifetime snapshot share one admission
  lock. If teardown wins, no mark is posted. A prior snapshot can still
  produce an Accepted post, but it cannot authenticate after revocation.
  Server-owned workers finish before the destructor returns. Unrelated
  producers must be quiesced by the application before destruction
- owner teardown retires the authentication driver and its continuation
  even after quit seals public timer cancellation. A continuation must
  validate the weak server token before touching any member
- admission metric callbacks run on the base loop and their exceptions are
  logged and contained

---

## 6. Failure Semantics
- worker-loop teardown should not leave stale entries in the base-loop map
- shutdown should tolerate already-closing connections
- backpressure configuration should not leave accepted connections permanently read-paused after drain
- callback lifetime must remain safe during server destruction
- drain timeout, immediate-stop escalation, scheduling failure, and server
  destruction produce explicit completion outcomes
- recoverable accept and accepted-socket setup failures close any untransferred
  fd and either continue admission or stop the server according to policy
- a business callback exception closes only the offending connection; server
  connection-map removal and later admission remain available
- global, per-peer, rate, peer-tracking-capacity, and authentication-timeout
  rejections have distinct counters/events; disabled limits reject nothing
- output sends rejected by connection/loop/server/global memory have distinct
  `TcpSendResult` values. A later-scope rejection rolls back earlier
  reservations, and close, write completion, queue rejection, allocation
  failure, or stop releases every accepted scope exactly once
- if authentication completion and its deadline race, whichever base-loop task
  executes first wins, and the later task is a no-op
- before publishing AuthenticationTimedOut, the base records cancellation
  against any still-unpublished connection. The owner serializes publication
  with this request. If cancellation wins, the owner closes the provisional
  socket without starting a read or publishing connection callbacks. The
  existing rollback handshake releases load, map and admission once. If
  publication wins, the normal owner close path remains available
- an immediate stop in progress shares its original counts and completion
  with stopGracefully observers. Stopping admission alone is insufficient
  to report AlreadyStopped
- stopping or removing a connection cancels its generation-tagged
  authentication deadline and releases active-per-peer accounting exactly once
- an aggregate worker stop signal that returns Accepted must eventually reach
  worker ack or a documented owner-unavailable rollback; it cannot be dropped
  because the normal queue is full
- `BaseReleased` is generation tagged and a stale release/ack is a no-op
- connection close reasons are preserved through worker cleanup and base map
  removal; shutdown escalation cannot overwrite an earlier peer/error reason
- establishment QueueFull rolls back the base map, selector load,
  active/per-peer admission state, and authentication deadline before the
  owner-loop rollback obligation releases the connection. No connection or
  disconnect callback is published for that unestablished object
- owner-establishment failure after queue admission preserves the cumulative
  Accepted socket counter/metric, publishes no connection callback for an
  object that never became connected, closes it on the owner loop, then rolls
  base map/load/active admission and its authentication deadline back exactly
  once through the lifecycle handshake
- establishment Shutdown/OwnerUnavailable is rejected before construction
  when the rollback obligation cannot be committed. If shutdown begins after
  that obligation is Accepted, EventLoop final drain keeps the obligation live
  until the base resolves it to disarm or owner-loop rollback
- allocation or injected construction failure before fd transfer closes the
  base Socket guard exactly once; partial-object unwind cannot own or close the
  same fd. Failure after TcpConnection construction resolves the already-armed
  owner rollback obligation; map/load/admission scopes are released according
  to their individual commit flags
- stop racing an establishment rejection marks the provisional transaction for
  rollback and cannot join the selected worker while its lifecycle obligation
  remains armed

---

## 7. Test Contracts
- `tests/contract/tcp_server/test_tcp_server_start_rollback.cpp`
  checks lifecycle capacity across repeated base initialization failures,
  partial worker startup, retry, stop completion and destruction
- `tests/contract/tcp_server/test_tcp_server_authentication_before_establishment.cpp`
  holds the owner before setup and between registration and publication,
  exercises stop re-entry before and after owner rollback, confirms final
  release on the worker, peer close and admission reuse, and checks
  authentication on the next peer. After admission only EOF or connection
  reset confirms peer closure. A timeout observer can request stop and
  defer destruction to a subsequent base-loop turn. Cover an extracted
  deadline continuation behind an earlier timer that quits and destroys
  the server in the same batch. Advance past the driver period after quit
  and verify no residual dispatch before a separate control timer fires once
- `tests/contract/tcp_server/test_tcp_server_immediate_stop_completion.cpp`
  verifies shared observations before and after join, including foreign
  observers, zero workers and a late first request after an immediate stop.
  Compare the same pending observer at worker quiescence for explicit drain
  and destruction before base dispatch
- `tests/contract/tcp_server/test_tcp_server_saturated_destruction.cpp`
  destroys an active server with both worker queues full and verifies
  owner close, completion drain and worker join. It also covers a queued
  establishment at destruction and zero-worker quit after destruction.
  Race authentication submission with destruction, including both ordered
  outcomes, and verify worker join and retirement without a late callback
  or residual graceful-stop timer, including after base-loop quit
- `tests/contract/tcp_server/test_tcp_server_saturated_removal.cpp`
  closes on base and worker loops while both base queues are full, then
  reuses the same admission slot before stop. It also checks owner release
  during re-entrant stop from an Accepted observer
- new connections are assigned to a loop and registered there
- configured round-robin, least-connections, queue-lag, and consistent-hash
  policies preserve exact worker assignment/load release
- close callback removes the connection through the base loop
- backpressure policy installed by TcpServer pauses and later resumes per-connection reads without breaking ownership rules
- destruction invalidates delayed removal callbacks safely
- stop() stops Acceptor, force-closes all connections, stops thread pool; idempotent
- `tests/contract/tcp_server/test_tcp_server_stop_active_write.cpp` verifies
  immediate stop during an active write plus completion-aware graceful output
  drain, repeated future observation, timeout force-close, and exact result counts
- `tests/contract/tcp_server/test_tcp_server_stop_soak.cpp` repeats stop()
  from worker-owned connections and verifies worker-loop teardown completes
  before the thread pool is joined
- `tests/contract/tcp_server/test_tcp_server_stop_multi_worker.cpp` verifies
  base-loop stop() drains multiple worker-owned connections and leaves base-loop
  bookkeeping empty after teardown converges. It also verifies that destruction
  on a quiescing base retires a disconnected worker connection on its owner
  without a late base post or worker callback exception.
- `tests/contract/tcp_server/test_tcp_server_stop_worker_active_write_soak.cpp`
  repeats base-loop stop() while worker-owned connections have active writes and
  verifies owner-loop teardown drains before base-loop bookkeeping reaches zero
- `tests/contract/tcp_server/test_tcp_server_stop_from_worker_callback_soak.cpp`
  repeats stop() re-entering from a worker-owned connection callback with
  multiple worker-owned connections and verifies base-loop bookkeeping still
  drains to zero
- `tests/contract/tcp_server/test_tcp_server_repeated_stop.cpp` verifies
  repeated base-loop stop() requests while a worker-owned connection is active
  remain idempotent and still converge on a single disconnect callback
- `tests/contract/tcp_server/test_tcp_server_contract.cpp` verifies
  server-level observer propagation, per-connection isolation, disconnect-
  callback containment, continued admission after the failure, finite global
  and per-peer admission, fixed-window rate rejection, bounded peer tracking,
  cross-thread authentication completion, unauthenticated deadline close, and
  complete continuation of a same-bucket population larger than the per-
  advance timeout budget
- `tests/contract/tcp_server/test_tcp_server_saturation_shutdown.cpp` fills
  normal and reserved queues on the base and every worker, exceeds ordinary
  queue capacity with live connections, and proves the O(worker-count)
  aggregate stop, BaseReleased/worker-ack handshake, empty admission state,
  join, and future completion
- `tests/contract/tcp_server/test_tcp_server_establishment_saturation.cpp`
  first injects a late TcpConnection construction failure and proves the
  connection Socket has not claimed the fd, the base guard closes it, and no
  accepted state is published. It next exhausts owner lifecycle-node capacity,
  proves owner setup failure closes the peer and rolls base map/load/active
  admission back without connection callbacks, releases capacity, and proves a
  later healthy connection on the same server. It then blocks a selected
  worker, saturates its normal and reserved functor capacity, and proves
  rejected establishment performs owner-thread connectDestroyed/destruction,
  exact base map/load/admission rollback, no connection callback, peer fd
  close, later healthy admission, and convergent stop
- `tests/contract/tcp_server/test_tcp_server_release_handshake.cpp` verifies
  generation-tagged worker cleanup, base release before worker ack,
  callback re-entry and exact-once join. It also re-enters stop from Accepted
  before zero-worker establishment for zero and nonzero drain deadlines
- `tests/contract/tcp_server/test_tcp_server_output_memory.cpp` verifies
  setup-time validation, per-loop/server/shared-global injection, typed
  rejection, hysteretic recovery snapshots, and zero pending bytes after
  worker/base stop convergence
- `gamenet_core_benchmark --scenario connections` provides live-burst and
  preloaded ready-backlog profiles. Worker-count scaling that is dominated by
  client/kernel handshake time is not evidence for per-worker accept

---

## 8. Deferred General Idle Policy

The active API implements only `unauthenticatedTimeout`: a base-loop admission
deadline that is canceled when the accepted connection is explicitly marked
authenticated. It does not implement a general connection idle timeout, and
this intent must not present one as current behavior.

The callback-free, generation-tagged DeadlineQueue substrate is active for
authentication and session-idle deadlines, but TcpServer still has no general
connection read-idle policy. Its first promoted form should define:

- activity timestamps updated by the TcpConnection owner loop;
- generation-tagged deadlines so stale expiry work cannot close a replacement
  connection;
- convergence through the normal close/remove and structured-reason path;
- ordering against peer close, force close, graceful stop, authentication
  deadline, heartbeat, and an optional explicit activity refresh;
- bounded 10k/100k deadline-storm memory and loop-lag evidence while reusing
  the shared bucketed deadline substrate rather than creating one TimerQueue
  callback per connection.

---

## 9. Review Checklist
- Does any callback still capture raw TcpServer lifetime unsafely?
- Is base-loop bookkeeping isolated from worker-loop teardown?
- Are shutdown and connection removal still explicit and predictable?
- Is the unauthenticated admission deadline kept distinct from the deferred
  general read-idle policy?
- Can any rejected attempt or repeated stop leave a live authentication
  deadline, driver, peer count, or unbounded peer-rate record behind?
