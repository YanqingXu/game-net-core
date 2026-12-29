# thread_affinity_rules.md

## KCP-C4

The non-installed validation child owns all transport/proxy/cycle mutation on
one explicit EventLoop. Its bounded phase timer observes native progress; it
does not block an owner waiting for supervision. The Python supervisor touches
only the child PID, logs and OS RSS; it cannot mutate loop-owned state. Stop
retains existing public lifecycle marshalling and drains through stopped.

## KCP-C3

Network loops own KCP and callbacks; management owns SessionManager and routing;
logic owns handlers/output. Only immutable bindings/targets and owned payloads
cross those domains. Routed and queued broadcast work rechecks binding on the
endpoint owner before send. Coordinator barriers never make one owner wait for
another owner. Teardown stops manager/logic/dispatcher admission before draining
network owners through KCP stopped and original native retirement.

## KCP-C2

KcpTransportEndpoint delegates send/close on the KcpSession owner and adds no
queue, timer or callback. Foreign callers marshal owned data through the captured
executor; requestClose alone delegates the pre-attached lifecycle lane, including
normal-queue saturation. Closed session precedence is inherited from KCP.
Both echo processes keep their owner draining through KCP stopped; the client
continues servicing ACKs through its finite receive window.

## UDP-C2

UdpTransportEndpoint is a separate composition component; UDP peer code has no
transport dependency. The adapter delegates on the same owner, installs no
callbacks and creates no scheduling/queue policy.

Peer slots/index/generations/queues, round-robin scheduling, idle timer and
callbacks belong to the UDP socket owner. send/open/close/snapshot reject foreign
mutation. requestClose/stop seal synchronized admission and notify a pre-attached
lifecycle node; ordinary data uses one coalesced bounded normal post. No foreign
callbacks or data fallback on lifecycle priority. Callback commitment shares the
close seal; reentrant callbacks may release handles/wrapper or replace peers.
An independent shared atomic scan request preserves newly sealed or completed
work behind the current scan cursor. Foreign callers touch only admission gates
and this request; the owner consumes it without weakening per-turn budgets.
Idle timer retirement is owner-only through the source-private lifecycle path,
including quit drain; it never posts to a sealed normal queue.

## UDP-C1

UDP socket/Channel/operation/callbacks and snapshot belong to one owner. Only bounded sendTo/stop admission is cross-thread; no foreign callbacks. IOCP terminal consumers retire on owner even after observer revocation. A weak quit participant cancels I/O and drains before loop shutdown.

## 1. Core Principle
game-net-core follows a reactor-style thread-affinity model.
Mutable reactor state belongs to a specific EventLoop thread.

### WS-C1

WS-C3 sequence tests keep session, callbacks, transport receipts and action ledger
on a real owner EventLoop. The test transport controls admission only. Queued
actions/continuations run through bounded owner admission; no foreign inline
fallback, timer sleeps or mock TLS success is evidence. Real WS/WSS stress keeps
old callbacks bound to their original generation and owner.

WS-C2: WebSocketTransport and WebSocketTlsSession share the connection owner.
TLS-ready starts Upgrade; only admitted 101 starts application callbacks. TLS
terminal, after bounded cipher EOF drain, triggers WS EOF retirement. No raw TCP
down shortcut or recursive plaintext dispatch. Cross-thread use remains bounded
ownerExecutor posting. Callbacks may release caller/context references.

WebSocketSession codec/control/timer state, callbacks, snapshots and destruction
belong to its connection owner. Foreign mutations reject before taking a self
lease; use bounded ownerExecutor posts with owned bytes. Handshake/ready/message/
pong/closed may re-enter send/close/abort/release. Recursive input leaves nested
Buffer untouched. One bounded continuation retires owned received frames at EOF.

### TLS-C1

SSL/BIO and TlsStream state belong to the connection EventLoop. Context is
immutable after factory publication. All TLS callbacks and destruction are
owner-only, may re-enter send/pause/resume/shutdown/abort, and never recursively
enter SSL. Foreign operations reject before taking a strong owner-object lease.
Applications marshal owned values through bounded executor admission.
TCP-down drains accepted TLS input on the owner under the same work budget;
continuation rejection settles SchedulingRejected without an inline fallback.

### RPC-C1

RpcChannel mutation, call/cancel/reply/close, message/disconnect hooks, snapshots
and destruction belong to its connection EventLoop. Foreign mutations return
WrongThread; applications marshal owned values through bounded executor posts.
Completion and handler callbacks are owner-only, may re-enter call/cancel/close,
and run after pending removal. No coroutine or inline foreign-thread fallback.

### RPC-C2

RpcTransport observations, send and abort, plus RpcTlsSession/bridge mutation,
snapshots and destruction are connection-owner operations. TLS-ready is the RPC
admission boundary. RPC/TLS callbacks may re-enter owner operations; pending
removal precedes completion and session settlement never recursively drains RPC.
One bounded owner post retires received RPC continuations before session closed.

## 2. EventLoop
- Each EventLoop has exactly one owner thread
- loop() must run only on the owner thread
- Poller operations must run on the owner thread
- pending functors are executed on the owner thread
- Windows completion batches are dequeued, decoded into distinct typed notices,
  and dispatched only on that EventLoop owner thread
- the IOCP dequeue width is validated in `[1, 64]` before Poller construction;
  changing the width never moves completion or Channel state off the owner loop
- Windows AcceptEx/ConnectEx submission, cancellation, Channel-observer
  revocation, and completion-obligation tracking are owner-thread-only; final
  drain performs only zero-timeout owner-thread polls
- every Windows AcceptEx slot is created, submitted, completed, generation-
  advanced, canceled, and reused only by the Acceptor base loop; Poller decodes
  the completed operation identity but never mutates slot policy
- production Accept/Connect/Read/Write notices are pulled and consumed by
  EventLoop under one bounded I/O budget. No completion path appends an
  operation identity to Channel or invokes `Poller::poll()`

## 3. Allowed Cross-Thread Interaction
Cross-thread interaction must go through:
- runInLoop(...)
- queueInLoop(...)
- typed EventLoopExecutor/control-source admission
- generation-tagged EventLoop lifecycle signal
- wakeup mechanism

No other direct mutation path is allowed for core loop state.

## 3.1 Runtime Profile A
- `SingleLoopInlineEvent` configures TcpServer with zero worker loops; accept,
  connection state, framing, handler, reply admission, and close all execute on
  the caller-owned EventLoop
- Profile A performs no network-to-logic handoff and publishes zero cross-domain
  handoffs; a same-owner framing continuation is scheduling, not a new owner
- each dispatch invokes at most the configured frame-count/byte budget; complete
  remainder is queued once through bounded owner admission
- continuation rejection closes and never falls back to recursive inline work
- inline handlers must not block; an observed wall-time overrun is terminal
- Profile start, stop, configuration, metrics observation, and destruction are
  owner-thread-only; cross-thread callers marshal through EventLoop first

### 3.1.1 HP1 Packet View Prestudy

- `PacketFramerViewPrototype`, the source Buffer, visitor execution, byte
  consumption, reset, and destruction stay on one connection EventLoop owner
- `visitFrames` preflights the current contiguous readable span without a
  callback, then invokes each visitor synchronously on that owner; it posts no
  EventLoop task and performs no cross-domain handoff
- a visitor may re-enter higher-level owner-only stop/close behavior but may
  not mutate the source Buffer or the same prototype. Nested visit and reset
  are rejected while the outer visit is active
- a `PacketView` cannot be saved, sent cross-thread, or held across `co_await`;
  cross-owner or suspendable work first calls `retain()` and later submits the
  resulting `OwnedPacket` through a typed bounded mechanism outside HP1
- after `visitFrames` returns and every borrowed view is dead, only the owner
  may call `Buffer::retrieve(consumedBytes)` or otherwise grow/trim the Buffer
- the optional HP1 TCP receiver runs only on the connection owner. Its bounded
  normal-queue continuation retains the connection and receiver, then borrows
  a fresh span from the message callback's Buffer on that same owner. Reentrant
  stop revokes later handlers immediately and defers Buffer mutation and
  transport close until the active visitor returns.

## 3.2 Runtime Profile B
- `MultiIoQueuedEvent` uses one base accept EventLoop, at least two TcpServer
  worker EventLoops for connection ownership, and one distinct caller-owned
  logic EventLoop
- framing, TcpConnection state, endpoint send/close, and route revocation stay
  on the selected network owner; the logic handler never mutates transport
- network producers submit immutable GameCommand values to the bounded shared
  queue and schedule logic drain only through the logic EventLoopExecutor
- one atomic scheduled-drain gate coalesces producers: the first unscheduled
  Accepted command posts, later commands merge, and a bounded drain queues at
  most one continuation without inline recursion
- logic output posts through the route's captured connection owner executor;
  that callback revalidates route generation before endpoint mutation
- queue saturation closes only the affected route; logic executor rejection is
  a Profile-terminal admission failure because already Accepted queue work may
  not be stranded
- Profile lifecycle/configuration remains base-loop-owner-only; metrics are an
  explicitly synchronized cross-thread snapshot, and the separate logic stop
  future must converge before the caller destroys the logic EventLoop

### 3.2.1 HP2 SPSC Mailbox Prestudy

- one fixed producer thread alone constructs and publishes slots; one fixed
  consumer owner alone visits, moves, destroys, cancels, snapshots terminal
  settlement, and detaches the mailbox source
- producer publication is release and consumer observation is acquire;
  consumer head publication is release and producer capacity observation is
  acquire. No mutex or role migration is permitted
- only the first empty→non-empty transition for one burst invokes the notifier.
  The consumer clears the pending bit only after observing empty and then
  rechecks tail so a concurrent producer cannot strand Accepted work
- a bounded drain may request a later owner turn but cannot recursively invoke
  the same drain. Visitor re-entry may revoke routes or begin stop because no
  queue lock is held
- Network→Logic and Logic→Network outbox directions use different mailbox
  objects and handles; neither thread directly mutates the other owner's route,
  transport, or business state
- stop/detach is consumer-owner-only. Producer calls that race it return a typed
  result or remain an Accepted obligation; no foreign thread clears slots

## 3.3 Runtime Profile C
- `MultiIoDedicatedFixedTick` uses one base accept EventLoop, at least two
  TcpServer connection-owner workers, and one distinct caller-owned tick
  EventLoop
- network owners only frame and submit immutable GameCommand values; command
  submission never posts, wakes, or directly invokes logic work
- the logic owner uses TimerQueue fixed-rate repeating cadence with explicit
  skip-missed or bounded-catch-up policy; fixed delay, busy wait, inline
  recursion, and unbounded replay are forbidden
- every tick drains at most `maxCommandsPerTick`; all handlers in that batch
  receive the same immutable tick sequence/cadence context and execute only on
  the tick owner
- output returns through the captured connection owner executor and revalidates
  route generation before endpoint mutation
- lifecycle/configuration is base-owner-only; timer setup/retirement and tick
  callbacks are logic-owner-only; synchronized metrics may be observed from any
  thread
- stop revokes handler admission before route/network teardown, and its logic
  future stays pending until cadence setup/retirement plus an in-flight tick can
  no longer invoke a handler

## 3.4 Runtime Profile D
- `MultiIoShardedHybrid` uses at least two TcpServer connection-owner workers
  and at least two distinct caller-owned logic EventLoops; one logic loop owns
  one cell, its FIFO, event drain, fixed-rate timer, and handler execution
- connection placement is configured only on TcpServer; stable key hashing
  independently selects a logic cell and never moves an established connection
- network owners run only bounded routing/framing and submit copied immutable
  commands; they never infer a cell from their worker index or mutate logic
- an event command posts one coalesced bounded cell drain; a fixed command posts
  no immediate logic work. Event drains stop at a fixed head, and the cell's
  fixed-rate tick releases the ordered prefix under one total budget
- handler output posts only through the captured connection owner executor and
  revalidates generation before endpoint mutation
- lifecycle/configuration is base-owner-only; each cell's timer/drain/handler
  callbacks are its logic-owner-only; synchronized metrics may be read from any
  thread
- stop revokes all routes, discards bounded queues, and keeps the aggregate
  logic future pending until every timer is retired and every committed cell
  callback returns

## 4. runInLoop
- If current thread == owner thread: execute immediately
- Else: enqueue and wakeup loop if needed

## 5. queueInLoop
- Enqueue only within the configured normal-plus-reserved hard capacity;
  saturation is explicit and never silently drops accepted work
- Capacity-aware callers use `tryQueueInLoop()` / `EventLoopExecutor::tryQueue()`
  and handle a false result
- Must ensure wakeup when loop may be blocked in poll
- Its reserve is not a lifecycle progress guarantee and must not be used by new
  internal control paths

## 5.1 EventLoop Control Sources
- Registration and unregistration are EventLoop owner-thread-only
- Registration access is source-private and must not be exported as an
  installed public scheduling API
- Registration happens before `loop()` and is bounded by
  `EventLoopOptions::maxControlSources`
- `EventLoopControlSource::notify()` may be called from any thread
- Each registered source owns one preallocated pending bit; repeated notify
  calls coalesce and allocate no queue node
- Control callbacks execute only on the owner thread, after active Channel and
  timer dispatch and before normal pending functors
- A source executes at most once per control round; self-notify is deferred
- Quit linearizes external control admission: Accepted work is final-drained,
  later external work returns Shutdown, and expired targets return
  OwnerUnavailable
- Final-drain completion and control-plane Shutdown are published together;
  later `quit()` calls cannot set executor owner-drain identity back to true
- During Draining, only the currently executing control callback may re-arm
  its own source; unrelated owner-thread work has no control-admission bypass
- User callbacks and business/data work are forbidden from using control
  sources merely to bypass queue admission

## 5.2 EventLoop Lifecycle Hub
- Lifecycle attach/detach and callback execution are EventLoop owner-thread-only
- `EventLoopLifecycleSource::signal()` may originate on any thread
- Signal performs no allocation: under the hub synchronization boundary it
  generation-checks the node and links its embedded dirty entry at most once
- Accepted signal is committed before return and must execute before that
  generation can be reclaimed; detach invalidates later signals but cannot
  discard an earlier committed signal
- Dirty callbacks are budgeted. Remainder/self-signal requests a later loop
  turn through wakeup and never consumes pending-functor capacity
- Quit transitions Running to Quiescing and seals new external lifecycle
  admission. The owner continues lifecycle drain and zero-timeout backend
  polling for ready work. Only the Linux experimental build allows an active
  quit participant to defer its own submission retry. Only an otherwise idle
  owner may use the bounded retry deadline in epoll. Deferred nodes stay
  committed through quit and consume the same dispatch budget when due
- FinalDraining runs already-accepted functors and committed internal work to a
  fixed point; only then may EventLoop publish Shutdown
- only Running may transition to Quiescing. Repeated owner or cross-thread
  `quit()` in Quiescing/FinalDraining is idempotent and cannot rewind the phase
  or rewrite a closed admission plane
- User/data callbacks may not use lifecycle nodes as a priority queue

- Partial active-Channel batches, ready timers beyond the current budget, and
  undrained control mailbox bits remain owner-loop/source-owned; continuation
  never transfers their callback targets through the pending-functor queue
- Every fairness budget is validated before `loop()` starts. Budget exhaustion
  causes an immediate/non-blocking next turn while timer, control, lifecycle,
  and accepted-functor phases continue between portions
- Fixed-rate timer catch-up remains normal owner-loop timer work: each replay is
  reinserted through TimerQueue, consumes a later timer budget slot, and never
  invokes the callback recursively. Once its configured consecutive catch-up
  count is exhausted, TimerQueue advances directly to a future cadence point
- Cross-thread timer add/cancel uses typed EventLoop admission. Accepted commits
  the metadata operation to the owner loop; QueueFull, Shutdown, and
  OwnerUnavailable are distinct, and rejected add returns no valid TimerId.
  Legacy timer creation maps those results to exceptions while legacy cancel
  intentionally discards them
- Foreign timer add publishes only synchronized weak pending metadata before
  normal posting. The source-local pending index is bounded by each loop's normal
  queue capacity. Only owner mutates cancellation/captures or the timer containers;
  owner cancellation also covers add functors already extracted for dispatch.
- DeadlineQueue is owner-loop-only. A driver may be one TimerQueue timer, but
  logical targets never receive one timer callback each; expiration policy runs
  after a budgeted advance returns generation-tagged values to the owner

## 5.3 Source-Private I/O Engine

- One EventLoop owner thread owns every Engine mutation: readiness
  register/update/cancel, accepted completion-submission commit, completion-
  cancellation commit, wait, phase transition, and notice dispatch state
- `IoEngine::wakeup()` is the only Engine method callable across threads; it
  interrupts the owner wait but grants no registration or operation admission
- Logical Engine mutations return `IoEngineOperationResult`; invalid identity,
  missing registration, conflict, unsupported capability, and physical
  Shutdown are distinct from Accepted. The stable EventLoop compatibility
  wrappers may map a rejection back to their historical exception contract
- `IoEngineAdmissionResult` applies to brand-new external work. Running accepts;
  Quiescing and Shutdown reject. Work already admitted by EventLoop before quit
  may still perform owner-thread cleanup and cancellation during final drain
- Engine wait only publishes notices. EventLoop alone invokes user callbacks,
  contains callback exceptions, invalidates stale active-batch slots, and
  continues budgeted dispatch in a later scheduler round
- On Windows, GQCSEx decoding, generation validation, terminal retirement, and
  source-private transport terminal bookkeeping are owner-thread-only. The
  terminal bookkeeping callback cannot invoke user code or re-enter EventLoop
- EventLoop alone pulls typed Accept/Connect/Read/Write notices after wait returns. It shares
  `maxActiveChannelsPerIteration` with readiness dispatch, revalidates the
  observer after every earlier callback, holds a surviving Channel tie, and
  contains exceptions under the ChannelEvent callback policy
- a revoked completion observer still enters its source-private consumer with
  `observerCurrent == false` to clear dispatch-terminal state. That path cannot
  call TcpConnection or user code
- EventLoop retires the last completion wait batch only after its direct notices
  and active compatibility observers have dispatched or been invalidated. A
  callback may remove or disable/re-enable its Channel, but that mutation cannot
  strand terminal transport state or preserve an unowned deferred pointer
- Completion cancellation is only a request plus a final-drain obligation.
  Only a validated terminal dequeue may clear that obligation
- `IoEngineOptions::maxCompletionNoticesPerWait` is backend capacity. It is
  compatibility-mapped from the legacy public IOCP option and is not an
  EventLoop scheduling/fairness budget
- On Linux, `EpollReadinessPort` owns register/update/cancel/wait and validates
  the EventLoop owner on every such call. Its eventfd `wakeup()` is the only
  cross-thread method and performs no callback or registration mutation
- epoll returns generation tokens to the port. The port resolves and validates
  each token before EventLoop can observe a Channel; an unknown/replaced token
  is stale work and is never dispatched
- one fixed native wait batch is separate from
  `maxActiveChannelsPerIteration`; a full batch reports backend budget
  exhaustion while EventLoop continues its normal bounded scheduler phases
- IOE-X1's raw io_uring Engine is non-installed and owner-thread-only. Enqueue,
  flush, wait, notice pull, cancel, quiesce, and shutdown all validate the
  constructing EventLoop owner; it exposes no direct cross-thread mutation or
  user callback in the first slice
- one-shot Accept/Recv/Send completion and ASYNC_CANCEL bookkeeping are decoded
  only by that owner. A cancel CQE never retires the target; only the matching
  slot-plus-generation target CQE may publish and retire the terminal notice
- SQ exhaustion returns `SubmissionQueueFull` synchronously. It may not block,
  invoke inline work, switch to epoll, or append to an overflow queue
- IOE-X2's non-installed completion pump is constructed, submitted, cancelled,
  driven, quiesced, and destroyed only on its EventLoop owner. The ring-fd
  Channel schedules nonblocking pump turns; it transports no completion data
- the pump's source-private quit participant is committed automatically by the
  first EventLoop transition to Quiescing. It may self-signal only to continue
  an already committed bounded final drain and may not execute business/user
  work through the lifecycle lane
- one pump turn consumes at most `maxNoticesPerTurn`; decoded remainder uses a
  lifecycle continuation and never a pending functor, recursive callback, or
  blocking wait. A drive failure remains observable and keeps final drain open
  until kernel, cancellation, notice, and callback obligations are silent
- the IOE-X3 single-connection driver is constructed, started, sent through,
  paused, resumed, closed, and destroyed only on the same EventLoop owner as
  its Pump. It exposes no direct cross-thread mutation path; a foreign call is
  rejected before socket, queue, identity, or callback state changes
- Recv/Send terminal consumers clear the exact active identity before invoking
  a driver callback. Re-entry may request pause, resume, send, close, or quit,
  but the outer frame revalidates phase/read desire before any repost and may
  never create a second active Recv or recursive callback
- the IOE-X4 connection Hub, every connection slot, operation-route entry,
  socket, queue, callback, and lifecycle transition are mutated only by the one
  EventLoop/Pump owner. Foreign Hub mutation is rejected before route lookup or
  admission; connection placement never migrates to another owner
- a routed terminal clears the fixed operation-route entry and the matching
  connection identity before invoking message code. Connection close callbacks
  run only after the outer Pump consumer depth returns to zero; callback
  re-entry may reuse a retired slot only with a new generation
- the Hub maintenance lifecycle source may only retry SQ-full cancellation and
  resignal bounded maintenance. It transports no CQE or business data and
  invokes no user callback; completion and close delivery stay on Pump dispatch
- IOE-X5 capacity/churn peers may perform socket syscalls on peer-owned ends,
  but they observe no Hub table, identity, queue, metric, or future. All 256
  route admissions, 64 replacements, callbacks, close decisions, and aggregate
  stop transitions remain serialized on the one EventLoop owner
- the IOE-X6 semantic adapter is configured, established, sent, paused,
  resumed, and force-closed only on its Hub/EventLoop owner. Its callbacks are
  owner-loop work and may re-enter adapter methods; queued high-water and
  write-complete notifications revalidate observer lifetime before invocation
- destroying an IOE-X6 adapter revokes only its observer. The owner-loop
  destructor requests route close, while Hub completion dispatch retains and
  retires the socket/operation obligations without touching the dead adapter
- IOE-X7 graceful request, final Send completion, native `shutdownWrite`, later
  Recv delivery/EOF, and any force escalation all execute on the same Hub owner.
  A peer may observe/read/write only its peer-owned socket; it cannot signal
  half-close by mutating Adapter or Hub state from another thread
- IOE-X8 permits only Adapter `trySend`, `tryShutdown`, and `tryForceClose` from
  foreign threads. They may copy/reserve and append to the Adapter's bounded
  command mailbox, then signal one EventLoop lifecycle source; they never call
  Hub, touch route identities, perform socket syscalls, or invoke callbacks
- owner and foreign command admission share one mutex-defined order. The owner
  drains at most the configured budget per lifecycle callback and self-signals
  while work remains; callback re-entry observes all earlier accepted commands
  before its newly admitted command. Configuration, establish, query, and
  destruction remain owner-only
- owner destruction may begin only after foreign facade calls have returned.
  Accepted mailbox work retains shared state and copied payload, never a raw
  observer; observer revocation therefore cannot create an off-owner callback
  or callback-after-destroy
- IOE-X9 listener construction/configuration, `listen`, `stopListening`, Accept
  submission/cancellation, factory invocation, accepted-fd admission, metrics,
  future publication, and destruction are Hub-owner-loop-only. The existing
  Pump remains the sole completion dispatcher; no listener callback, route
  mutation, socket syscall, or generation transition runs on a foreign thread
- Hub `listening`, `listenerMetrics`, `phase`, and `metrics` observe mutable
  listener/route/operation state and therefore assert the same owner before
  reading. They are not cross-thread snapshots; a foreign query fails before
  accessing any non-atomic Hub field
- an Accept terminal clears its exact operation-route generation before the
  connection factory may re-enter. The outer frame revalidates Hub/listener
  phase before transferring the accepted fd or rearming, and one Pump turn
  remains bounded by `maxNoticesPerTurn` across Accept/Recv/Send together
- Hub stop seals/closes the listener and requests exact Accept cancellation
  before route close and Pump quiesce. Explicit listener stop may retry a
  temporarily full cancellation SQ through the existing owner maintenance
  source; it never blocks, spins, or adds a pending functor
- IOE-X11 Server construction, configuration, start/bind/listen, connection-set
  mutation, lifecycle observation, graceful stop, force escalation, stop-future
  publication, and destruction are one EventLoop-owner-only operations. The
  Server adds no cross-thread lifecycle method; foreign callers must marshal to
  that owner, while established Adapter Send/Shutdown/Force calls retain only
  their existing IOE-X8 mailbox permission
- listener settlement binds Adapter identity and future before the owner
  connection callback. Connection, message, high-water, write-complete,
  close-info, and close callbacks may re-enter Server/Adapter owner operations;
  each outer frame revalidates Server phase and observer membership before
  accepting more work or touching a provisional Adapter
- the Server lifecycle continuation is bounded owner control work. It may
  observe immutable futures and self-signal while physical listener/route drain
  remains, but it carries no CQE or business data, invokes no user callback,
  never blocks, and detaches before requesting final Hub stop
- IOE-X12 Server configuration, start/bind/listen, placement selection,
  listener control, aggregate observation, pool join, final publication, and
  destruction are accept/base-owner-only. Cross-thread callers receive no new
  Server mutation path; only the existing Adapter Send/Shutdown/Force mailbox
  remains cross-thread capable while an Adapter facade is alive
- the accept owner may obtain peer address and post one ownership envelope but
  never establishes an Adapter or invokes connection/message callbacks. The
  selected worker is immutable after accepted post; only that worker may
  create, bind, mutate, stop, and destroy its Hub routes and Adapter observers
- RoundRobin, QueueLag, and ConsistentHash selection call the existing
  EventLoopThreadPool selector on the base owner. LeastConnections reads atomic
  worker reservations on the base owner and uses the same rotating tie cursor;
  workers may only decrement their own reservation after admission rejection or
  physical close, never choose or migrate placement
- each worker pre-attaches one quiesce participant during pool startup. Stop
  signals coalesce without pending-functor admission, drain bounded owner work,
  may self-signal until Adapter/Hub retirement, and detach only after Hub/Pump
  destruction on that worker. A worker-loop quit forces the same path
- the base pre-attaches one quiesce participant before start. It sequences
  listener retirement, handoff settlement, worker stop, accept-Hub destruction,
  pool join, and final publication without blocking inside any worker callback;
  a base-loop quit force-escalates and keeps final drain open until all owners
  report silence
- IOE-X13 Engine Connect enqueue/cancel/terminal consumption, Hub attempt
  mutation, Client configuration/connect/restart/disconnect/stop, timer
  mutation, provisional/established Adapter ownership, observation, final
  publication, and destruction are one EventLoop-owner-only operations
- IOE-X13 adds no cross-thread Client facade. Foreign callers must marshal
  lifecycle work to the owner; only an established Adapter retains the bounded
  IOE-X8 Send/Shutdown/Force mailbox permission. Connect/timeout/retry work is
  never posted through a foreign or unbounded queue
- Connect, timeout, retry, settlement, connection, message, close-info, and
  connection callbacks execute on the owner and may re-enter Client lifecycle
  methods. Continuations must revalidate the exact lifecycle generation,
  current attempt/Adapter identity, desired state, and Client phase after every
  callback before publishing, retrying, or mutating newer state
- IOE-X13 owner quit is observed through a pre-attached lifecycle participant,
  not a pending functor or timer. It force-seals Client admission and drives
  exact Hub/Connect/Route cleanup through FinalDraining before EventLoop may
  publish Shutdown
- the IOE-X14 portable contract does not create a shared backend execution
  thread. Each production or experimental Server/Client, its connection state,
  callbacks, lifecycle transitions, observations, and final publication remain
  on that runner's documented EventLoop owner
- X14 native peer operations touch only their raw socket. They normally run on
  the peer thread; the Windows pressure fixture permits one bounded inbound
  write from an owner callback before release/acquire synchronization hands all
  later raw-socket work to the peer thread. No raw socket operation overlaps
  that handoff, and neither operator inspects or mutates connection-owned state.
  The only foreign connection calls are the existing bounded `trySend`,
  `tryShutdown`, and `tryForceClose` admissions
- X14 connection, message, high-water, write-complete, close-info, and
  disconnect callbacks may re-enter owner-safe Server/Client/connection methods.
  The portable trace records their owner and order after the existing backend
  has revalidated its own identity/generation; the trace adds no callback
  forwarding thread or synchronization domain
- X15 installation creates no execution or callback thread. An installed
  `IoUringTcpServer` or `IoUringTcpClient` retains the same caller-supplied
  EventLoop owner, owner-only configuration/lifecycle/observation/destruction,
  callback re-entry checks, and bounded Adapter-only foreign admission as its
  build-tree X11–X14 implementation
- Completion Engine, Pump, Driver, and Hub destruction is owner-only. Pump-
  based destructors require an already-published physical stop and perform no
  wait; a live accepted obligation is a fail-fast precondition violation, not
  permission to block the EventLoop owner or execute a destructor drain
- Pump initialization is owner-only and admits no operation before its Channel
  and lifecycle participant are attached. Registration failure is rolled back
  on that owner with a nonblocking empty-Engine Shutdown before constructor
  unwind

## 6. Channel
- Channel update/remove must occur on its owning EventLoop thread
- handleEvent executes in EventLoop thread unless explicitly documented otherwise
- active-batch epoch/index assignment and invalidation are owner-thread-only
- successful remove invalidates the Channel's current batch slot before the
  caller may release ownership; dispatch never dereferences an invalidated slot
- slot invalidation remains mandatory between budgeted dispatch portions, when
  removal originates from a timer, control, lifecycle, or functor phase
- remove/re-register changes the registration generation and stops remaining
  callbacks from the old readiness snapshot
- source-private retirement of the currently executing removed Channel is an
  inline owner-loop operation and never uses pending-functor admission

### 6.0.1 HP3 Epoll Slot Dispatch Prestudy

- slot registration/update/cancel, native-token decode, notice iteration,
  begin-stop, settlement and destruction are confined to the constructing
  owner thread; the portable prototype has no cross-thread wakeup method
- decode invokes no callback. EventLoop-style dispatch occurs afterward and
  revalidates slot identity before a callback; callback re-entry may cancel or
  reuse another slot without recursive decoding
- fd lookup is owner-only control-plane work. Wait-side decode uses only packed
  slot index/generation, fixed slot state and batch-local notice storage

## 6.1 Connector and TcpClient
- Connector mutation, retry/timeout handling, Channel cleanup, and connected-fd
  publication are owner-loop-only
- Connector `state()` and `retryEnabled()` are atomic diagnostic snapshots;
  they do not grant cross-thread mutation rights
- Connector callbacks execute on the owner loop and may re-enter its lifecycle
  methods; code continuing after a callback must revalidate request generation
  and may not unconditionally overwrite a state published by that re-entry
- TcpClient is the cross-thread facade. Non-owner lifecycle calls use typed
  executor admission and owner-thread calls execute inline only while executor
  admission is still accepting
- TcpClient publishes a latest-accepted generation under its admission mutex,
  releases that mutex, and only then executes Connector, TcpConnection, or
  user callback code
- A rejected facade call cannot advance the published generation and cannot
  stale an earlier Accepted operation
- An accepted explicit connect observed while the current TcpConnection is
  already disconnecting is owner-loop state, separate from automatic retry,
  and survives that old connection's remove callback
- Direct connection close publishes its intent before owner-loop teardown.
  Client admission and owner rebind must honor that publication, including
  while a non-owner shutdown is waiting for lifecycle dispatch. Removal takes
  the admission mutex before the connection mutex and releases both before
  Channel cleanup, Connector restart or callback re-entry
- TcpClientControl calls mutate only their shared generation-tagged mailbox
  and signal one lifecycle node; they never directly read TcpClient fields
- The control lifecycle callback snapshots the latest request, releases the
  mailbox lock, and invokes TcpClient only on the owner loop while the mailbox
  still publishes a live target
- TcpClient closes the mailbox and detaches the lifecycle node on the owner
  loop before destruction, so stale handles return OwnerUnavailable
- CR0 commits mailbox replacement only with a successful signal. The same
  node stops Connector on quiescence. Apply committed cleanup on the owner
  without a second public admission. A quit notification alone cannot advance
  facade ordering past a queued disconnect. Do not start recovery in drain.
  Public control re-entry from that node always uses external admission.
  Check this under the lifecycle lock, including callbacks nested in cleanup.
  Recheck the loop phase after a failure observer and after asynchronous
  cancellation before publishing a retry or terminal failure decision.
- Client decoding, epoch changes, deadlines and request settlement belong to
  the client loop. Hand off owned values only. The gateway management loop
  alone verifies its session indexes. A coordinator may compare the two
  observations but cannot access either loop's mutable state.
- In CR1, construct and retire both TcpClients on one additional C loop.
  Compare the actual C, M, L and two connection owner thread identities.
  Only the coordinator waits. Use checked posts and value snapshots across
  loops. Read addresses on the connection owner and never infer the player
  from worker notification order.
- In CR2 only the coordinator may block on the loopback relay. Correlate
  diagnostic failure on C with the sole connecting client, then observe a
  subsequent owner turn before changing the listener. Follow cross-thread
  facade stop with an owner barrier. A synchronous close observer can
  supersede a pending replacement before removal.
- CR3 stages real old replies on C and expiration callbacks on that same
  loop. The coordinator releases L and N gates directly. M authenticates
  and validates delayed same-transport operations in one turn. Do not post
  an unchecked transport-only mutation after validating a generation.
- CR4 posts a whole reconnect group to C in one turn. The slow reader has
  its own loop. Only the coordinator performs blocking relay I/O. L may
  pause outside a queue lock until the coordinator releases it. N and M stay
  runnable. N publication order across workers need not match transport
  allocation. M routes by original bindings and holds two resident results.
- CR5 uses a continuing client loop C and two retiring owners X and Y.
  Only the coordinator joins, observes stop futures and releases bounded
  gates. External stops use copied controls. Retire application timers on
  the running owner before quit. After sealing, permit only owner cleanup
  and previously admitted work. Never post a barrier to a retired loop.
- CR6 keeps a separate C, M, L and two N owners for the continuing pair.
  Only the coordinator starts successive fixtures, paces requests and
  acknowledges sample boundaries. Run each CR case to full join before
  switching its diagnostics. The external supervisor samples by child PID.
- CR6.1 takes diagnostic snapshots on the coordinator between settlement
  and acknowledgement. Temporary threads must still exit and join in each
  scenario. Each of the five resident loops registers on its own thread
  before the coordinator opens the first temporary case. Storage follows
  the allocating thread, regardless of which thread deletes a block.
  Serialization of allocation metadata cannot cover networking, callbacks,
  waits or thread joins.
- CR6.2 may observe thread metadata in the supervisor, never in a reactor
  callback. The five persistent owners register on their own threads.
  Calibration callbacks must run outside the observed gateway process.
  No thread may be paused or redirected to aid measurement.
- CR6.3 checks the slow frame on S. The coordinator verifies the relay's
  actual bytes before forwarding. It may acknowledge diagnostic snapshots
  after joins and before unmapping, outside the stage lock. Only the
  supervisor reads its child process's memory accounting.

## 7. TcpConnection
- State transitions occur on owning EventLoop thread
- `connected()` and `disconnected()` are cross-thread-safe snapshot observers;
  no other loop-owned state becomes cross-thread-readable through them
- `droppedNotificationCount()` is a cross-thread-safe atomic diagnostic
  snapshot and does not expose other loop-owned state
- Actual socket write/read handling occurs on owning EventLoop thread
- Cross-thread send request must be marshaled back into loop thread
- Graceful shutdown seals the same atomic admission word used to reserve
  output. Already accepted executor payloads retain their reservation across
  owner-loop rounds and must drain before the owner half-closes the socket
- A last output release or rollback may signal the connection lifecycle node
  from either thread. Half-close stays owner-only and cannot depend on normal
  functor capacity or an optional write-complete callback
- The owner checks for a pending force request and a terminal close phase
  before transferring accepted output and again before continuing IOCP writes
  after re-entry. A non-owner may publish the request while the owner is
  dispatching one batch, before the next lifecycle visit
- output-memory admission before marshaling may update only the connection's
  fixed atomic connection/loop/server/global reservation chain. It invokes no
  callbacks and grants no cross-thread access to Buffer, Channel, segment, or
  server-map state
- Socket-option mutation, context access, callback replacement, connection
  establishment, and connection destruction are owning-EventLoop-thread only
- `TcpConnection::setSendBufferSize()` follows that socket-option rule. A
  capacity driver may invoke it from the established callback before sending,
  but never from its client/management thread
- Mandatory output-buffer, backpressure, write-interest, and disconnecting
  half-close transitions occur before optional high-water/write-complete
  callback submission
- Optional high-water/write-complete callbacks use capacity-aware normal-queue
  admission; rejection is counted and cannot throw across the mandatory state
  transition
- Windows low-water read resume executes inline on the owner loop and cannot
  depend on ordinary pending-functor capacity
- because that resume may invoke a re-entrant message callback, its caller must
  recheck connection teardown and pending-overlapped-write state before
  continuing the outer write transition
- Windows overlapped read/write submission and completion consumption execute
  on the connection owner loop. A synchronous non-pending submit error
  converges immediately through the owner-loop error/close path and must not be
  converted into a fabricated Channel event
- Windows output-segment enqueue, front-offset advancement, segment removal,
  chunk submission, and close-time discard are connection owner-loop-only.
  Cross-thread send owns only its admitted immutable payload until the
  executor moves it into that queue
- Windows read-storage allocation, bounded reuse, submission, and final
  release are connection owner-loop-only. A pending `WSARecv` keeps the same
  allocation until its real normal/error/cancellation completion is consumed
- transport fixed-storage accounting updates occur only at owner-controlled
  allocation/construction/release/destruction boundaries. The public
  process-level snapshot is cross-thread-safe, approximate across concurrently
  changing categories, and grants no access to owner-loop objects
- Buffer retention growth, arm state, trim, and snapshots are owner-loop-only;
  no retention observation becomes cross-thread-safe merely because Buffer is
  embedded in TcpConnection
- `TcpConnection::memoryRetentionSnapshot()` is likewise owner-loop-only.
  Capacity profiles spanning worker loops post one sampling task through each
  endpoint executor and aggregate returned values off-loop; they never read
  Buffer or transport fields directly from the management thread
- TcpConnection socket close, completion-obligation consumption, lifecycle
  detach, Channel removal, and disconnected publication are owner-loop-only
- on Windows, force-close requests cancellation, removes the Channel observer
  and numeric Poller registration, then explicitly closes the socket on the
  owner loop. A later completion with a revoked observer may run only the
  source-private terminal-retirement path; it cannot invoke connection/user
  callbacks, and decoded-but-undispatched completions keep final close pending
- on Linux, TcpConnection disables and removes its Channel registration before
  explicitly closing the socket, so the released numeric fd cannot collide
  with a stale Poller entry during callback-driven reconnect
- cross-thread terminal requests signal the lifecycle node and do not depend on
  normal/reserved functor capacity

### 7.0.1 HP4 Output Segment Chain Prestudy

- enqueue, prepare/complete/fail one batch, stop, cancellation, broadcast owner
  batch publication and destruction are constructing-owner-only
- the prototype exposes no direct cross-thread mutation. A future foreign
  owned send would first own bytes, reserve bounded admission and marshal that
  value through the existing owner mechanism
- prepare/complete invoke no user callback and reject nested prepare. Formal
  callbacks may run only after mandatory offsets, pending bytes and transport
  interest/completion state are settled

### 7.0.2 HP5 Credit Lease Prestudy

- one constructing owner alone mutates connection slots, local connection/loop
  pending bytes, cached credit, stop state and generation reuse
- shared server/global parents expose atomic reserve/release only; they own no
  loop state and invoke no callback
- foreign local-lease mutation is rejected before local state observation. The
  production public cross-thread send remains on its exact atomic admission path
- refill reserves parents in hierarchy order and rolls earlier scopes back on
  later failure. Owner stop/cancel returns every retained parent credit before
  shutdown can settle

### 7.0.3 HP6 Adaptive Scheduler Prestudy

- the constructing owner alone updates fixed phase deficits and planner stop
  state; observations and returned quotas transfer no EventLoop work ownership
- planning invokes no callback and cannot recursively plan. A future runtime
  applies quotas only on its owner and settles mandatory state before re-entry
- foreign plan/stop is rejected before mutable planner state is read. Existing
  cross-thread EventLoop admission and wakeup paths remain the only runtime path

## 8. Logger
- Logger is process-global and is not owned by an EventLoop
- Log emission and configuration may be called from any thread
- Callback configuration is snapshotted under Logger-internal synchronization
- Output callbacks run without the configuration lock and may be concurrent
- Callback-owned sinks and captured mutable state require their own synchronization
- `resetForTesting()` requires a quiescent test boundary

## 9. TcpServer Shutdown
- Initialization installs each participant on its own loop. After a failed
  pool start only the base loop survives. Detach its provisional participant
  there and never call into a worker loop after the pool has joined it
- Base dispatch defers stop while the pool initializes. Stop and retirement
  cancel provisional connections under the owner publication lock. Actual
  Channel rollback and any completion drain stay on the connection owner
- Graceful-stop requests may originate on any thread
- Acceptor state, connection-map state, drain timers and aggregate stop
  decisions are base-loop-only. A failed cross-thread handoff can publish
  SchedulingFailed on the submitting thread without running a stop
- Per-connection shutdown and force-close remain marshaled to each connection's
  owner loop
- Drained, ForcedAfterTimeout and ForcedByImmediateStop follow worker join.
  Destruction publishes ServerDestroyed to a pending observer before join.
  Never block a participating loop on the future or release worker dependencies
  on that signal. Wait for destructor return from outside the participating loops
- Immediate-stop observers can join the current operation from any thread.
  The base never holds the observer mutex across worker shutdown or join
- Base-loop stop admission and each worker aggregate use lifecycle sources, so
  the number of stop-control signals is bounded by workers rather than
  connections
- Worker cleanup signals base bookkeeping without blocking; base publishes
  generation-tagged BaseReleased only after map/admission release; worker ack
  follows final Channel/callback cleanup
- Explicit aggregate stop cannot quit/join the thread pool before every
  current worker generation has acked
- Ordinary disconnect and destructor cleanup use pre-registered lifecycle
  sources even when both pending-functor capacities are exhausted. Destruction
  revokes the server and releases base state before committing independent
  worker retirement. Pool quit drains that commitment and cancellation
  completions before join. A worker must never require another base turn
  to finish teardown
- EventLoopThreadPool thread-count/policy configuration, start, stop, loop-list
  observation, loop selection, and connection-load accounting are base-loop-
  only. Off-owner control fails before pool state is read or mutated. Queue-lag
  selection may lock each worker's pending-functor queue for a snapshot but
  never reads worker-owned Channel, timer, connection, or completion state
- EventLoopThreadPool has one explicit `Idle -> Started -> Idle` state machine.
  A negative thread count, repeated start, or configuration mutation while
  Started is rejected before worker publication, selector state, or load
  accounting changes. Failed partial startup joins published workers and
  returns to Idle; stop in Idle remains an idempotent cleanup boundary
- selector decisions never migrate an established connection; the selected
  loop owns it for its full TcpConnection lifetime
- TcpServer constructs and associates per-loop/server output budgets before
  accepting connections. Low-frequency snapshot aggregation may lock only the
  budget-container metadata; no send acquires that lock or a process-global
  mutex
- TcpServer establishment is admitted through the selected worker's bounded
  normal functor queue. Before base-thread construction of the worker-owned
  TcpConnection, one worker lifecycle rollback obligation must already be
  Accepted; this obligation carries cleanup only and is not an establishment
  priority lane
- TcpConnection construction may run on the TcpServer base loop only while the
  base Socket guard remains the sole fd owner through every fallible setup
  step. The connection claims the fd as its final non-throwing constructor
  action, and the base guard is released under the pre-armed rollback record's
  synchronization boundary before later fallible bookkeeping
- QueueFull, Shutdown, OwnerUnavailable, or a later setup exception rolls back
  base-map/load/admission state on the base loop, then calls connectDestroyed
  and releases the last unestablished TcpConnection reference on its selected
  owner loop. TcpConnection construction, establishment, destruction, and
  final shared-owner release may not escape this transaction
- A worker lifecycle callback that observes an establishment transaction still
  being resolved re-arms only itself. This accepted obligation participates in
  final drain, so worker quit/join cannot overtake the base decision
- the worker rollback registry is capped at its normal pending-functor
  capacity. Reaching that cap rejects the raw accepted fd before
  TcpConnection construction and does not expand lifecycle-lane storage

## 10. Listener Error Policy
- Acceptor and TcpServer accept-error policy callbacks execute on the base /
  Acceptor owner EventLoop
- Runtime accept retry timers and Channel read-interest changes remain confined
  to that same owner loop
- A policy callback may choose Retry or Stop; neither action permits direct
  worker-loop mutation
- Windows Retry cancels the whole submitted AcceptEx generation and may
  replenish the fixed pool only after every cancellation completion has been
  consumed and the retry delay has elapsed
- accepted-socket callbacks may re-enter `stop()`; code after callback entry
  must not assume that the listener or any newly replenished slot remains live

## 11. Callback Exceptions
- EventLoop exception handlers execute on the affected EventLoop owner thread
- TcpConnection exception observers execute on that connection's owner loop
- Asynchronous callback exceptions never migrate cleanup to another thread;
  Continue/Quit and connection close actions reuse normal owner-loop paths
- Thread-init exceptions cross back to the creator only through the synchronized
  EventLoopThread startup handshake

## 12. Wakeup
- Wakeup write can be invoked cross-thread
- Wakeup read/clear is handled in loop thread
- Wakeup is a scheduling signal, not business event delivery
- An IOCP wakeup packet may share a dequeue batch with real I/O; consuming the
  signal must not stop translation of the remaining completion entries
- IOCP producers may only change the Poller-owned atomic pending bit and post
  the packet won by a false-to-true transition; only the EventLoop owner may
  clear that bit after dequeue
- A producer ordered before the owner clear merges into the current awake
  iteration; a producer ordered after the clear must post the next packet.
  Tests must cover both orderings so reset cannot strand accepted work
- Scheduling handles hold their admission-state synchronization through the
  wakeup call. EventLoop destruction closes those states before destroying the
  Poller, so an admitted producer cannot race a destroyed completion port

## 13. TcpServer Admission
- Global/per-peer active counts, per-peer rate buckets, peer-table expiry, and
  the authentication DeadlineQueue/driver belong to the server base EventLoop
- Worker-loop authentication completion is a request marshaled through the
  base-loop executor; base-loop execution order resolves deadline races
- Copy the weak server token under the same lock that seals authentication
  admission and revokes that token on the base. Drop the lock before
  posting, dispatching observers, retiring connections or joining workers
- The base records a pre-publication expiry before invoking the timeout
  metric. The connection owner alone changes transport state. Publication
  and cancellation serialize without holding a lock across a user callback
- A driver advance extracts only its configured budget. If ready deadlines
  remain, one base-loop continuation advances another batch; no per-connection
  callback is submitted to a worker or the general functor queue
- Admission metric callbacks execute on the base loop and may not move socket
  or connection lifecycle work onto an arbitrary caller thread

## 14. Metrics Export
- MetricsExporter has no owner EventLoop and may receive concurrent calls from
  multiple producer loops
- recorder callbacks execute synchronously on the original hook thread and do
  not move producer work to another thread
- InMemoryMetricsExporter synchronizes only its own aggregate maps; it never
  mutates reactor or game state
- snapshot rendering and any future blocking export I/O must run outside hot
  owner-loop callbacks
- recorder adapters contain exporter exceptions at the observability boundary

## 14.1 Phase 4/5 Game Handoffs
- OL5 paces traffic only on the coordinator. M checks both worker identities,
  generation retirement and owner budgets. N checks its own read pause.
  Only the supervisor acknowledges formal process sample tickets.
  Publish the ticket before placing its log block on the bounded writer
  queue. The writer must terminate before verification can start.
- OL5.1 confines the optional page census to the diagnostic coordinator
  after M returns. Only the coordinator opens and closes the join window.
  Serialize application slot allocation and return across all threads.
  Never run loop callbacks under the slot lock.
- OL4.1 scopes allocation attribution to synchronous bulk sends on N.
  Match deallocations on the actual releasing thread. Only the coordinator
  queries page metadata, outside the tracking lock and after M returns.
- In OL4 only the external coordinator waits for a sample acknowledgement,
  after the management observation has returned. Management reads its own
  collections and public thread-safe counters. Keep owner-only framer and
  socket inspection on N. Collect native process metrics outside the child.
- OL3 probes the slow reader on its own network loop and compares real
  worker identities on management. Test-only handler, output and dispatch
  pauses are fresh bounded gates released directly by the coordinator.
  No gate holds a queue lock. Management advances at most one expiry
  batch per turn, allowing resident traffic before the next advance.
- In OL2 the external coordinator releases a fresh bounded handler gate
  directly. Never hold a gateway lock at this test pause. Network owners
  publish close information by value. Management alone stages replacements,
  sweeps real deadlines and replays the two delayed application notifications
  in reverse binding order. A worker never waits for another loop to retire.
- In OL1 the coordinator drives the wire and paces complete windows. Only
  management advances expiry and validates the heartbeat timestamp. Verify
  two different network owners, distinct from management and logic, on
  every window. A receipt cannot authorize clearing another owner's work.
- For installed gateway quiet points the coordinator stops issuing new test
  traffic, waits for receipts or explicit cancellations and retries bounded
  observations. Management compares both indexes and public thread-safe
  counters. Network owners publish per-transport framing observations by
  value. Independent snapshots are not a simultaneous cross-loop total.
  Never block an owner waiting for another owner or for an IOCP completion.
- SessionManager/player/session indexes remain management-loop-owned; its
  cross-thread posts return typed admission and accepted posts publish one
  terminal result
- SessionBinding is an immutable cross-thread validation capability; its atomic
  current-generation check grants no mutation or owner-loop access
- LogicLoop validates a tracked generation on its owner immediately before
  handler and output callbacks
- In the installed TCP gateway, management checks the original transport and
  generation when consuming a result. The network owner rechecks the binding
  before send. Replacement may overlap an executing handler. Neither check
  provides a lock over application code or a transport write.
- Only the connection owner samples the read pause and configures its send
  buffer. When an ordinary gateway post fails, check the control close result.
  A failed management notification must not trigger off-owner session mutation.
- Stop requested from a gateway callback may revoke further output. Settle
  logic on its owner, revoke bindings on management and finish each scheduled
  send on its network owner. Only the external coordinator may wait for
  participating loops, and it must be able to release a paused worker directly.
- Pipeline I/O, management, logic and endpoint handoffs must inspect typed
  admission. A rejected data handoff may request terminal endpoint close through
  the endpoint control-safe close path but may not mutate endpoint state
  off-thread
- Broadcast routing is management-loop-only. Dispatcher outstanding admission
  may be concurrent but mutates only the fixed atomic owner-task ->
  owner-byte -> global-byte reservation chain; endpoint sends still execute
  only on their endpoint owner loops
- Broadcast owner identities are first-observation registry metadata. Their
  immutable registry publication may take a registration mutex, but repeated
  reservation, rollback, completion release, shutdown, and snapshot paths do
  not acquire it
- PacketFramer retention growth, trim, reset, and snapshots remain on its
  single caller-owner thread and never schedule their own continuation

## 15. Forbidden
- Direct Poller mutation from non-owner thread
- Direct Channel mutation that changes registration from non-owner thread
- User callback execution in ambiguous thread context
- An unbounded emergency/control queue
- Treating the public `queueInLoop()` reserve as guaranteed lifecycle capacity
- Using the lifecycle lane to run successful connection establishment or user
  callbacks; its establishment role is limited to rollback of a transaction
  whose normal queue admission failed or whose owner establishment threw
- Executing Connector, TcpConnection, or user callback code while holding the
  TcpClient admission mutex
- Waiting for an IOCP completion after a synchronous submit failure that
  established no kernel-owned completion obligation
- Deferring current-Channel destruction through the normal or reserved pending
  functor queue
- Blocking an EventLoop owner thread while waiting for BaseReleased, worker
  ack, or an IOCP completion
- Publishing EventLoop Shutdown while the lifecycle hub or IOCP retained
  completion set is non-silent
- Ignoring a Phase 4/5 handoff result or leaving an Authenticating/Online
  connection live after the handoff required for progress was rejected

## 16. Fault and Endurance Drivers
- fault clients may own and operate their own raw sockets but must not mutate
  TcpServer or TcpConnection loop-owned state directly
- injected callback, overload, reset, and shutdown paths retain the existing
  base-loop and connection-loop callback affinity
- the endurance supervisor owns a child process and evidence files only; it has
  no access path to Reactor mutable state
- “Occasionally safe” thread behavior without rule support
# KCP-C1 thread boundary

KCP engines and session mutation belong to one owner loop. Native input/update
never calls user code; output only attempts bounded UDP admission. Message and
completion callbacks run after returning from KCP. Normal bounded work handles
data; the pre-attached lifecycle source handles close/stop/quit only. Allocator
hooks are private to the vendored copy, installed once and scoped by thread-local
arena context; they must not affect another upstream KCP linked by a consumer.
KCP and nested UDP timers retire on their owner before stopped, even during quit.
The UDP closed bridge preserves IdleTimeout without overwriting an earlier KCP seal.
After message/ACK callback reentry, owner observes quit/stop before further data
work. Internal close-reason commits take the stop mutex before the session gate;
an already sealed local stop cannot become Timeout/Failed on callback return.
