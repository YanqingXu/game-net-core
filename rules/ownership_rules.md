# ownership_rules.md

## KCP-C4

The validation executable owns real KCP engines and public native UDP proxies
until all original operations retire. Proxies add no unbounded queue. Current
cycle ledgers and receive copies have explicit bounds and are released between
cycles. The supervisor owns exactly one child per declared sample and joins it;
an interrupted/restarted child cannot satisfy continuous-duration evidence.

## KCP-C3

Broadcast plans/tasks retain endpoint references, owned payload and revocable
binding values, not SessionManager or PlayerSession. A binding does not extend
manager/transport/loop life. Release manager on management and stopped LogicLoop
on logic; keep KCP wrappers and network owners alive until stopped. Exactly-once
local transport receipts and zero dispatcher/logic/native residue are separate
from remote application receive counts.

## KCP-C2

The application owns the endpoint, which owns a session handle with weak
transport observation. It cannot retain a KCP transport or EventLoop. Immutable
peer identity and generation isolate stale endpoints. Adapters install no
callbacks; existing KCP callback leases and exactly-once pending settlement
remain authoritative. Examples release wrappers only after stopped/native drain.

## UDP-C2

The separate UdpTransportEndpoint owns only a peer handle, whose server reference
is weak. Adapter lifetime cannot extend socket, server or EventLoop lifetime.

Active server state owns bounded slots/queues and one settlement lease. Handles
weakly observe it and retain immutable id/generation plus synchronized close
gates; they can outlive server/loop safely. Weak timers/posts/bridges do not form
cycles. Reservations include the sole native in-flight send and release before
send callbacks. Closing peers remain charged until one closed callback at zero;
stopped waits for peer/timer/native retirement. Late receipts use original
generation and cannot address replacement state. User callbacks run under a
dispatch lease and may release caller references.
The shared scan request owns neither server nor loop. A C1 start refusal before
registration has no stopped callback obligation: synchronous unstarted stop must
permit C2 node retirement and release of its settlement lease during quit drain.
Quit cleanup must remove the actual idle timer registration before clearing its
TimerId and emitting stopped; rejected public cancellation is not retirement.

## UDP-C1

UDP wrapper owns state; active state has an explicit lease until stopped. Lifecycle callbacks are weak. Queued/in-flight packets retain count/byte reservations until exactly one completion. OVERLAPPED/address/WSABUF/payload survives cancellation until dequeue. Current removed Channels retire after dispatch; callbacks may release wrapper. Stopped follows zero native/queue/budget residue and callback clearing.

## 1. Core Principle
Ownership must be explicit.
A module should either:
- own an object
- borrow an object
- observe an object
It must not blur these roles.

### WS-C1

WS-C3 test generations own finite ledgers and copied wire. Test transports weakly
observe sessions; no harness callback cycle may retain a generation. One stale
closed handle may be intentionally retained across replacement to test isolation,
then released; all weak session/connection observations must expire after drain.
Accepted transport data is independently accounted as pending/drained/discarded.

WS-C2: WS owns a narrow transport which weakly observes TCP/TLS. The WSS wrapper
owns TLS and its bridge; TLS callbacks own bridge; bridge owns WS. No cycle.
Accepted TLS/WS EOF continuations survive context release using owned state.
Combined closed follows both terminal cleanups and reconciled zero ledgers;
active wrapper abandonment must not reentrantly force-close TCP from a deleter.

Caller/context owns WebSocketSession; the session weakly observes TCP and borrows
its outliving loop. Weak timers own no session; accepted continuations lease only
session and bounded owned input. Dispatch leases self across callback release.
Input/fragment/control buffers have separate finite limits. Cleanup precedes one
closed callback, including EOF after raw context release. Explicit abort precedes
owner teardown; context destruction must not force-close TCP reentrantly.

### TLS-C1

Caller/context owns TlsStream; it weakly observes TCP and borrows the outliving
owner loop. Shared immutable TlsContext outlives SSL. SSL owns the internal BIO,
stream owns the network BIO; both directions have fixed BIO capacity. Queued
plaintext/cipher input has byte/count limits. Timer closures are weak; owner
dispatch leases self across callbacks. Cleanup/cancellation precede the single
terminal callback. Forward TCP-down and close/abort before loop teardown.
At TCP EOF, a bounded accepted owner continuation may retain the stream while
already received cipher records drain. TLS closed ends callback/session lifetime;
raw TCP-down may precede it. Callback closures retain their session state.

### RPC-C1

The caller/context owns RpcChannel, which weakly observes its connection and
borrows the outliving EventLoop. Timer/reply closures are weak; dispatch takes
a self lease. Pending entries own callbacks and charged count/bytes until a
single terminal removal, before invoking user code. Input frames own their
payload; no borrowed Buffer span survives dispatch. The application wires both
message and down callbacks and closes channels before owner-loop teardown.
Owner-thread destruction settles pending callbacks as Shutdown; callbacks are
contained and cannot prevent remaining obligations from being settled.

### RPC-C2

RpcChannel owns its narrow RpcTransport; bundled transports weakly observe TCP
or TLS and borrow the outliving owner. RpcTlsSession owns TLS and its callback
bridge; TLS callbacks own the bridge, bridge owns RPC, and its transport weakly
observes TLS.
No strong cycle exists. Accepted EOF/settlement continuations retain owned data
and bridge lifetime after TCP context release. Session closed ends callback-state
lifetime after pending/inbound/timer cleanup and buffered RPC dispatch retirement.

## 2. EventLoop
- EventLoop owns its Poller
- EventLoop owns wakeup-related resources it creates
- On Windows, the owned Poller exclusively owns the wakeup-pending state and
  completion-port handle. Producers own neither; a successful false-to-true
  transition grants only the obligation to post one signal packet before
  returning
- EventLoop owns the fixed control-source slot table, pending bitset, and
  registered callback storage
- EventLoop owns its dynamic lifecycle hub, attached-node registry, intrusive
  dirty links, generation counters, and callback storage
- EventLoop does not own business-layer connection semantics
- EventLoop may temporarily own one already-removed current Channel until its
  active callback frame returns; this narrow retirement lease owns neither the
  fd nor its upper business object
- EventLoop retains a partial active batch and cursor across budgeted turns.
  Intervening owner-loop removal nulls the indexed observation before Channel
  ownership is released; no continuation queue owns Channel
- TimerQueue retains ready metadata not selected by the current timer budget,
  and the fixed control mailbox retains bits not selected by the current
  control budget

## 2.1 EventLoopControlSource
- A source handle is a copyable, non-owning scheduling capability
- A handle neither owns nor extends EventLoop lifetime
- Only the non-installed source-private control registry may create or revoke
  registrations; public callers cannot claim internal slots
- The registering subsystem owns the obligation to unregister on the owner
  thread before its callback target is destroyed
- EventLoop owns callback storage until unregister or EventLoop destruction
- Slot generation invalidation prevents copied stale handles from addressing a
  replacement registration

## 2.2 EventLoopLifecycleSource
- A lifecycle source is a copyable, non-owning, generation-tagged signal
  capability; it does not extend EventLoop or participant lifetime
- EventLoop owns an attached node from successful owner-thread attach until
  detach has invalidated its generation and all committed dirty/callback work
  for that generation has drained
- The node embeds its dirty-set link. Cross-thread signal may lock and mutate
  that link but allocates and owns no queue node
- Callback storage may retain the participant until detach reclamation; cycles
  from participant-owned handles back into the participant are forbidden
- A stale source owns nothing and cannot address reused node storage

## 2.3 Source-Private I/O Engine

- EventLoop uniquely owns one dual-interface adapter object. The byte-stable
  `unique_ptr<Poller>` member is only IOE-R1 storage compatibility; production
  EventLoop calls use the source-private Engine interface
- Engine readiness state borrows Channel. Accepted cancellation removes the
  exact registration; EventLoop invalidates the active-batch generation before
  the higher layer may release Channel ownership
- `commitCompletionSubmission` is called only after the kernel accepted an
  operation. A supplied lease then owns operation storage until terminal packet
  dequeue; synchronous submission rejection creates no Engine ownership
- `commitCompletionCancellation` adds a final-drain obligation but does not
  consume a packet or release its storage. Repeated cancellation commit is
  idempotent at the current IOCP backend
- EventLoop owns callback dispatch and containment. Engine owns no user callback
  and may not extend a callback target beyond its registration/operation lease
- The Engine remains Quiescing through EventLoop FinalDraining. Physical
  Shutdown and backend release occur during owner-thread EventLoop destruction
- On Linux, `EpollReadinessPort` owns the epoll descriptor, internal eventfd,
  fixed native/decoded batch storage, and registration identity maps. It borrows
  Channel targets and owns no callback or socket
- a `ReadinessNotice` is a value snapshot that borrows its target only after
  source-plus-generation validation. Removing the registration erases that
  generation before Channel release; a stale kernel token therefore owns and
  addresses nothing
- the public/platform-internal `EPollPoller` remains a compatibility shell over
  the same native port. EventLoop's production adapter uses the port directly
  and does not restore raw `epoll_event.data.ptr` delivery
- the IOE-X1 experimental target owns its io_uring fd, SQ/CQ mappings, SQE
  mapping, fixed operation slots, staged-submission identities, internal cancel
  obligations, and ready notices. It is neither installed nor owned by the
  production EventLoop adapter
- each accepted one-shot operation owns its address/buffer storage and optional
  source-private lease until the matching terminal CQE becomes a move-only
  notice. A successful Accept notice owns the accepted fd until the owner
  explicitly releases it; otherwise notice destruction closes it
- quiesce retains every active slot and lease through target cancellation
  completion. The standalone Engine may close the ring only after explicit
  Shutdown and terminal-notice consumption prove zero active/staged/cancel/
  notice/owned-byte state. Destruction with a live obligation fails fast and
  never clears the slot or lease as fallback cleanup
- the IOE-X2 pump owns its IOE-X1 Engine, borrowed-fd Channel registration,
  lifecycle-participant handle, finite dispatch state, and stop promise. The
  caller owns and outlives the pump and EventLoop; neither the Channel nor the
  lifecycle handle owns the ring fd or extends EventLoop lifetime
- until both Pump source registrations succeed, construction retains sole
  rollback ownership. A Channel or lifecycle registration failure has admitted
  no operation, removes any earlier source, and moves the empty Engine to
  Shutdown before partial-object unwind
- an Accepted pump operation retains storage and its optional lease through
  the matching terminal CQE and source-private consumer frame. Pump stop may
  remove its Channel and detach its lifecycle node only after every decoded
  notice and active consumer frame is retired; a failed drive owns no right to
  release or transfer a still-kernel-referenced slot
- the Pump, Driver, and Hub callers must retain their objects until physical
  stop futures are ready. Their destructors release only already-silent source
  and Engine storage; they neither acquire convergence ownership nor perform a
  timed wait. Violating this precondition terminates instead of hiding accepted
  work loss behind best-effort cleanup
- the IOE-X3 driver uniquely owns one transferred established socket, one Pump,
  the active Recv/Send identities, bounded FIFO send segments, copied pending
  bytes, first close reason, metrics, and stop promise. The caller owns and
  outlives the driver and EventLoop, retains the driver through all consumer
  frames, and does not close the transferred socket
- each accepted driver Send owns its copied bytes until terminally sent or
  counted discarded during close. The driver retains the socket through Pump
  Engine shutdown; only the physical Pump-stopped hook may close it, publish
  the driver stop future, and invoke the close consumer
- the IOE-X4 Hub uniquely owns one Pump/Engine, one finite connection-slot
  table, one fixed operation-route table, one maintenance lifecycle source,
  aggregate byte accounting, and the Hub stop promise. It creates no ring or
  Channel per connection
- a Completion Engine operation slot remains owned by its terminal notice
  generation until `takeNextNotice()` transfers that notice to Pump dispatch;
  a decoded-but-undispatched notice cannot share its slot with a newer route
- each admitted Hub route uniquely owns its transferred socket, generation,
  callbacks, active identities, copied FIFO, first close reason, metrics, and
  connection stop promise. A route slot is reusable only after both target
  terminals, all queued bytes, and the old socket are retired; reuse advances
  generation before any replacement callback can observe the slot
- connection-local close owns no right to stop the shared Pump or release a
  neighbor's operation/byte reservation. Hub/EventLoop stop retains every route
  and operation mapping through aggregate Pump physical shutdown, then closes
  sockets and publishes all connection futures before the Hub future
- the IOE-X5 capacity fixture owns every peer socket until test teardown and
  transfers exactly 320 established Hub ends across 256 initial plus 64
  replacement admissions. Rejection or route retirement closes each transferred
  end once; the fixture never shares ownership of a Hub end or grows Hub tables
- the IOE-X6 adapter borrows its EventLoop and Hub and transfers one established
  socket into exactly one Hub route. A shared internal terminal state, owned by
  the Hub callbacks and returned future, outlives adapter observer destruction;
  it owns no socket and cannot release an Engine lease itself
- Hub route stop publication remains the physical ownership boundary. The
  adapter publishes its semantic terminal future only after the Hub route
  future proves socket close, operation retirement, and byte convergence, and
  before invoking surviving close observers
- IOE-X7 graceful shutdown transfers no new ownership: the Hub retains every
  preaccepted Send segment through successful transmission, then retains the
  half-closed socket and Recv lease until peer terminal or force escalation.
  `shutdownWrite` neither releases the socket nor completes the route future
- IOE-X8 foreign Send admission copies the payload and transfers that copy plus
  one command slot and byte reservation to shared Adapter state. Rejection
  retains nothing. Moving a command to the owner transfers the payload to the
  existing Hub send obligation or reconciles it as terminal-cancelled bytes
- the Adapter mailbox and lifecycle signal own no socket, Hub route, or facade.
  Owner-side observer destruction seals and clears the mailbox only after
  active calls return; the Hub remains the unique owner of socket, operation,
  and physical stop-future retirement
- IOE-X9 `listen` transfers one already-bound/listening socket to the Hub on
  every result. The Hub listener uniquely owns that socket, its finite set of
  Accept identities, callback factory, metrics, close reason/error, and stop
  promise until all Accept terminals retire and the listener future publishes
- each successful Accept notice owns its accepted fd. The Hub first wraps it in
  RAII, invokes a factory that owns no fd, and transfers it directly to exactly
  one connection Route only on successful `addConnection`. Rejection, factory
  failure, listener stop/re-entry, or notice destruction closes it exactly
  once; no raw accepted fd is retained by a callback or side queue
- listener stop owns pending Accept cancellation through exact terminal
  notices. Closing the listening socket seals new kernel admission but does not
  erase those obligations. Hub/Pump stop publication requires zero active
  Accept routes, a closed listener socket, all connection routes retired, and
  zero Engine notices/leases/owned bytes
- the IOE-X11 Server uniquely owns one Hub and every provisional or established
  Adapter facade. It borrows and is outlived by its EventLoop. The Server-created
  listening socket transfers exactly once to the Hub on `listen`; accepted fds
  still transfer directly from completion-notice RAII to Hub route ownership
  and are never owned by the Server or Adapter callback
- an accepted-connection settlement owns no fd. It transfers only the exact Hub
  route identity and shared physical stop future into one provisional Adapter,
  then transfers that Adapter into the Server's bounded active set. Every
  rejected settlement publishes the Adapter's rejected terminal state before
  the Server releases the provisional observer
- graceful Server stop retains all established Adapters until their Hub route
  futures prove accepted-byte reconciliation and socket retirement. Only after
  the listener future and every Adapter terminal are ready may the Server stop
  its Hub; the Server future is published after the Hub future and before any
  legal owner-side destruction
- the IOE-X12 accept Hub uniquely owns its listening socket and Accept
  operations but owns no established connection route. Each successful Accept
  is held by one RAII Socket until a bounded worker post accepts a shared
  handoff envelope; rejected posts destroy that envelope on the accept owner
- an accepted worker post uniquely owns the envelope and fd until its exact
  worker callback runs. That callback releases the fd only into its worker Hub,
  whose `addConnection` consumes both accepted and rejected descriptors. No
  raw fd is copied into placement metrics, retry storage, or another worker
- one worker load reservation is created with an accepted handoff post. It is
  rolled back on worker admission rejection and otherwise remains paired with
  the Adapter until physical close publication. Pending handoff settlement and
  load retirement are exact-once even during Server or EventLoop shutdown
- every IOE-X12 worker uniquely owns one Hub/Pump/Engine and its Adapter set.
  The base Server retains only shared worker-control state and immutable stop
  summaries; it cannot destroy a live Hub. Worker lifecycle continuation first
  observes Hub stop, then destroys it on that worker before reporting cleanup
- IOE-X12 Server stop retains the accept Hub until its listener and Pump stop,
  retains handoff envelopes until worker settlement, and retains the thread
  pool until every worker reports owner-side Hub destruction. The final future
  precedes only legal base-owner Server destruction and follows pool join
- an IOE-X13 accepted Connect submission transfers one Socket owner and a
  copied destination address into the Hub's finite attempt state. The Engine
  retains only the shared attempt lease; neither the CQE, timer, callback, nor
  Client keeps a second fd owner. Failure/cancellation closes the attempt Socket
  after its exact terminal; success releases it once into normal Hub Route
  ownership, whose `addConnection` consumes accepted and rejected outcomes
- the Client uniquely owns its Hub plus one provisional or established Adapter,
  and borrows an outliving EventLoop. The timeout/retry TimerIds, lifecycle
  source, generation, and callback bundle own no socket or operation lease.
  Adapter settlement transfers only Route identity/future, never fd ownership
- restart, disconnect, timeout, stop, callback re-entry, and owner quit may mark
  an attempt stale and request exact cancellation, but must retain the Hub
  attempt and Engine lease through the target terminal. A replacement Connect
  starts only after the older kernel-active attempt is terminal, except that a
  success notice already being consumed has released its operation identity
- IOE-X13 Client stop retains provisional/established Adapter observers until
  Hub settlement/Route retirement, retains the stopped Hub summary until owner-
  side Hub destruction, detaches its lifecycle source, and only then publishes
  the Client future. Copied futures own summaries only and cannot mutate Client,
  Hub, Adapter, socket, timer, or EventLoop state
- the IOE-X14 semantic driver owns only test synchronization, immutable payloads,
  normalized observations, copied stable connection handles where the existing
  API permits them, and final summary values. It never owns or transfers a
  production Channel/IOCP operation or experimental Connect/Route/Engine lease
- each X14 raw peer socket has exactly one test operator at a time. The normal
  peer thread retains it through close; the Windows IOCP pressure fixture first
  permits one bounded owner-callback inbound write, then release/acquire
  synchronization transfers all subsequent peer read/half-close work to the
  peer thread. An accepted backend connection remains owned by
  `TcpServer`/`TcpConnection` or the io_uring Hub/Adapter topology; publishing a
  pointer or shared facade for bounded foreign admission does not transfer
  transport ownership
- final X14 publication follows backend-native physical retirement. Production
  Server stop follows connection removal and worker convergence; production
  Client destruction follows its disconnected observation; experimental Server
  and Client summaries retain their Hub/Adapter state until every listener,
  Connect, Route, operation, notice, socket, timer, command, and byte obligation
  is zero. The normalized trace cannot make early destruction legal
- X15 package/export metadata owns no runtime object and extends no runtime
  lifetime. The installed consumer owns and outlives its EventLoop and façade;
  the façade continues to own its Adapter/Hub/Pump/Engine composition and may
  release it only after the existing physical stop summary is ready. Installing
  headers transfers no socket, operation lease, Route, timer, command, or byte
  ownership

## 3. Poller
- Poller does not own Channel
- Poller only maintains registration/mapping relationship
- Poller backend state must not outlive EventLoop
- The IOCP Poller owns its atomic wakeup-pending bit until owner-thread
  destruction. A queued wakeup packet owns no EventLoop, Channel, callback, or
  business payload; it only represents one-or-more logical scheduling requests
- Poller erases a registration only after exact fd-plus-pointer validation; it
  cannot erase a same-fd replacement on behalf of a stale Channel
- Native IOCP entries are decoded into fixed `CompletionNotice` value snapshots
  before scheduler publication. Each notice preserves operation address plus
  submission generation, kind, bytes, native error, terminal status, borrowed
  observer source/generation, and a source-private consumer
- terminal dequeue retires exactly that generation's kernel/final-drain state.
  An operation-owned terminal observer may update source-private transport
  bookkeeping on the owner thread, but owns no callback target and cannot
  invoke user code
- a retained operation lease owns only source-private operation/transport state;
  it does not grant application execution permission or keep TcpConnection
  ownership alive. The lease transfers to the typed wait batch at dequeue and
  survives observer dispatch/revocation. EventLoop releases it after the whole
  active batch is dispatched; direct native test consumers retire it explicitly
- the configured IOCP dequeue width borrows a prefix of the Poller's fixed
  64-entry storage; it allocates no packet array and owns no completion
- production Accept/Connect/Read/Write terminal results remain distinct typed
  notices and are never stored in Channel. Kernel-terminal bookkeeping and
  consumer-terminal bookkeeping are separate: dequeue clears native pending,
  while the direct consumer clears dispatch pending even when its Channel
  observer was revoked. A source-private slot cannot be reused between those
  two transitions
- every accepted observer-bound submission freezes the observer source and a
  process-unique Channel registration generation. EventLoop validates that
  source, Channel identity, and frozen generation before a callback and holds
  the Channel tie through it. A stale or same-address replacement observer
  still runs source-private consumer retirement but cannot reach TcpConnection
  or user code
- Channel owns no completion operation, result, link, or queue. Its stable 0.3
  header retains three unreachable private pointer-sized slots only for
  same-line source fingerprint/layout continuity; Channel.cc and every Engine,
  Poller, Acceptor, Connector, and transport path leave them uninitialized and
  never read or write them
- `IocpOperation` owns no publication link. Each accepted operation is retained
  only by its source-private driver/pool/attempt lease and the typed wait batch
- an IOCP retained lease owns operation storage but is not by itself a shutdown
  obligation. A successfully submitted operation canceled during teardown is
  marked exactly once as outstanding; packet dequeue clears the mark and
  releases any retained lease even when the Channel observer is null
- synchronous non-pending submission failure creates neither retained nor
  outstanding ownership
- fixed-storage accounting owns only atomic byte observations. It owns no
  Poller, completion entry, Channel, operation, or EventLoop and cannot extend
  any of their lifetimes

### 3.1 HP3 Epoll Slot Dispatch Prestudy Ownership

- the prototype arena owns one fixed slot array, free-index stack, finite
  notice array, fd control map, generations, batch epochs and counters; it owns
  no epoll fd, EventLoop, Channel, socket, callback or payload
- one active slot borrows an opaque target until exact cancel. A notice borrows
  that target only while its slot index/generation remains current; cancel or
  reuse revokes the observation before target release
- a native token is a value identity and owns nothing. Slot reuse advances its
  generation before the replacement target becomes visible
- stop retains active registration obligations. Shutdown/arena destruction is
  legal only after exact cancellation leaves zero registrations and notices

## 4. Channel
- Channel does not own fd by default
- Channel belongs logically to one EventLoop
- Channel may observe an upper-layer owner through tie/weak_ptr mechanism
- Channel callback dispatch must respect observed owner lifetime
- EventLoop active-batch slots observe Channel only while the matching
  registration generation remains valid
- successful remove revokes that observation before ownership may be released

## 5. TcpConnection
- TcpConnection owns its input/output buffer members
- each Buffer exclusively owns its vector storage. A retention trim transfers
  readable bytes into replacement storage before releasing the historical
  allocation; it owns no socket, EventLoop, protocol state, or callback
- TcpConnection owns its cumulative optional-notification drop counter
- TcpConnection does not own EventLoop
- TcpConnection lifecycle should be coordinated through shared ownership where needed
- Callback-triggered lifetime risks must be explicitly guarded
- An admitted deferred high-water/write-complete callback temporarily shares
  connection ownership; a rejected callback submission retains no delayed
  ownership and must not interrupt connection progress
- On Windows, the posting transport owns each `OVERLAPPED`, `WSABUF`, and
  referenced backing buffer until exactly one normal, error, or cancellation
  completion is consumed. A synchronous non-pending submission failure creates
  no completion ownership obligation
- For Windows writes, the Core-private IOCP transport owns a deque of stable
  string segments on behalf of TcpConnection. `WSABUF` borrows only the current
  segment suffix; the segment outlives the pending completion and is released
  only after its offset reaches the end or close has consumed every pending
  completion
- Cross-thread Accepted send owns one immutable string allocation in its
  executor closure, then transfers that allocation into the segment deque.
  Neither the legacy output Buffer nor a transport mirror owns a second full
  copy
- The output admission word retains both reserved-byte accounting and its
  permanent close seal. Graceful half-close does not release queued payloads:
  their executor closures and byte reservations survive until actual write
  progress or explicit terminal discard. Public snapshots expose bytes only
- Each Windows TcpConnection IOCP transport uniquely owns at most one optional
  4 KiB read allocation. `WSABUF` borrows that allocation only while the read
  obligation is pending; no pool or cross-EventLoop return path exists, and
  final close releases it only after the completion is consumed
- TcpConnection owns its socket until explicit owner-loop close. After close,
  the IOCP transport and/or Poller retain operation storage until every
  completion obligation is consumed; object destruction is not the close
  trigger
- On Windows, TcpConnection revokes the Poller's non-owning Channel/numeric
  registration after cancellation is requested and before the `SOCKET` is
  closed. Frozen operation identity plus retained transport storage owns the
  remaining completion-drain obligation; numeric handle reuse cannot collide
  with the old Channel, and a revoked observer cannot regain user-callback
  ownership
- On Linux, TcpConnection revokes the Poller's non-owning Channel registration
  before closing and releasing the numeric fd; later connectDestroyed cleanup
  is idempotent and cannot erase a replacement Channel that reused that fd
- TcpConnection's lifecycle node may retain the connection close state through
  completion drain, but it detaches before final connection ownership is
  released

### 5.1 HP4 Output Segment Chain Prestudy Ownership

- the chain owns one fixed segment ring, offsets, in-flight view metadata and
  byte counters; it owns no socket, Channel, EventLoop, connection, callback or
  output-budget identity
- an owned segment exclusively owns a moved string. A shared segment retains
  immutable storage plus a bounded slice; gathered views borrow those segments
  only until exact completion/failure
- partial completion transfers no storage and copies no suffix. Fully consumed
  or explicitly discarded segments release exactly once
- broadcast chains share one immutable payload owner; each chain independently
  owns its segment reference and terminal byte obligation. Route-generation
  rejection retains no reference in that target chain

### 5.2 HP5 Credit Lease Prestudy Ownership

- each shared parent budget owns only atomic reservation metrics; shared
  ownership keeps it alive until every loop lease has returned its credit
- one loop lease owns fixed connection slots, their generations and pending
  bytes, local loop usage, retained credit and settlement counters
- a connection handle is non-owning identity. Retire/reuse invalidates the old
  generation, and cancel records outstanding bytes before slot release
- idle credit remains owned by the lease but reserved in every shared parent;
  trim and stop return it in reverse hierarchy order. Destruction is an
  emergency RAII return, not evidence of a correctly settled lifecycle

### 5.3 HP6 Adaptive Scheduler Prestudy Ownership

- the planner owns fixed policy/deficit arrays and one in-plan guard only; it
  owns no queue item, callback, EventLoop, Channel, timer or continuation
- phase observations and decisions are values. Applying a quota cannot extend
  the lifetime of observed runtime work
- HP6-B/C allocate no pool, reclaim item, connection field block or NUMA state
  because their evidence launch conditions are unsatisfied

## 6. Timer / Scheduled Tasks
- Timer containers own timer metadata
- Pending foreign adds are owned by their admitted normal functors. A bounded
  source-local weak index observes them until insertion/rejection/teardown; it
  owns no callbacks and never retains unknown-cancel tombstones. Owner cancellation
  clears a pending callback before capture destruction can reenter, while the
  already accepted functor retains only cancelled metadata until it drains.
- Scheduled callbacks do not imply ownership of arbitrary target objects
- Cancellation semantics must be explicit
- Source-private lifecycle timer retirement is synchronous owner cleanup in any
  loop phase: retire the registration, suppress an extracted callback and clear
  the TimerId afterward. The current dispatch lease may finish. Consume the
  one-use permission before destroying captures; public admission stays sealed.
- `TimerScheduleResult::Accepted` transfers timer metadata into current or
  already-accepted owner work. A rejected result carries no valid TimerId;
  EventLoop shutdown discards future timer metadata rather than extending loop
  lifetime until deadlines fire
- Repeating cadence mode and consecutive catch-up count are TimerQueue-owned
  metadata; neither creates ownership of the callback's captured targets
- DeadlineQueue owns only key/generation/deadline bucket metadata. Returned
  expirations are values and own no connection, session, callback, or EventLoop
- TcpServer owns its graceful-stop coordination state. Returned shared futures
  own neither TcpServer nor its callback dependencies. ServerDestroyed can be
  observed before worker join. Keep worker dependencies through destructor
  return and base-loop cancellation state through its own final drain
- The base owner retires the graceful drain timer at completion, immediate
  escalation or destruction. An outstanding future does not require the
  timer callback to remain registered
- An immediate stop retains a shareable completion through join. Observers
  joining before completion retain that result across later calls. An
  unobserved immediate result can be retired after join
- TcpServer owns base stop-generation bookkeeping and one aggregate participant
  record per worker; each worker loop owns execution of its aggregate lifecycle
  node
- In zero-worker mode the base registry retains the participant callback
  independently of the server's participant list. Failed startup must detach
  that node before dropping the list and keep the server stop source usable
- Base-local admission temporaries expire before observers can re-enter
  removal. Queued authentication carries a name and weak identity only.
  A worker connection's context must be releasable on that worker even if
  the base is inside an observer or still has an unprocessed mark
- A server callback may request stop but must not release the last
  TcpServer owner inline. Defer destruction until its base-loop callback
  stack has unwound. The destructor joins the server's own workers.
  Application-owned threads must stop using the server before teardown
- Base connection-map ownership is released before BaseReleased is published;
  the worker owns Channel/callback cleanup until its generation-tagged ack
- Each established server connection has one owner retirement entry. Normal
  close transfers the entry to the base for identity-checked bookkeeping and
  back to the owner for release. Stop and destruction may take over that
  obligation. A connection close callback must not own or borrow TcpServer
- Explicit stop owns the pool through all worker acks and join. Destruction
  supersedes a pending stop, releases base records and commits retirement
  before worker quit. Worker cleanup and pending cancellations must drain
  before the destructor returns from join
- EventLoopThreadPool owns only per-worker selection metadata and numeric
  connection-load observations. TcpServer retains connection/map ownership,
  and each connection's EventLoop assignment remains fixed until release
- Acceptor owns its retry timer; stop/destruction cancels it before Acceptor
  storage is released
- on Windows, Acceptor owns one bounded fixed pool and every slot in it; each
  slot exclusively owns its accepted socket, `OVERLAPPED`, address buffer, and
  generation until accepted-fd transfer or terminal cleanup. Poller retains
  shared fixed-pool storage independently for each submitted operation through
  its terminal packet
- AcceptEx fixed-pool byte accounting follows that shared pool-state lifetime,
  not the shorter Acceptor pointer lifetime, and therefore remains nonzero
  while any Poller lease still retains the slot vector
- successful accepted-fd handoff removes the socket from its completed slot
  before user/server callback entry. A replacement operation may reuse that
  slot only after the old completion was published; it then owns a new socket
  and a new generation
- stop may revoke all slot Channel observers and release Acceptor ownership
  only after marking every submitted slot as a shutdown obligation. Retry
  retains Acceptor ownership and consumes every canceled slot callback before
  replenishing the same fixed-capacity pool
- Connector owns its Channel and connecting socket. Its cancellation self guard
  temporarily owns Connector for mandatory completion cleanup, while Poller
  independently owns the final-drain obligation and retained ConnectEx state;
  neither lease substitutes for the other

## 7. Accepted Socket Failure
- Acceptor owns an accepted fd until it transfers that fd through the new-
  connection callback
- TcpServer owns the transferred fd until TcpConnection construction succeeds
- Every rejected or failed accepted-socket setup path closes the fd exactly once
- TcpConnection performs all fallible construction work before its Socket
  claims an accepted fd. If construction fails, partial-object unwind owns no
  fd and the TcpServer Socket guard remains the sole closer; after the final
  non-throwing claim, TcpServer releases that guard before leaving the
  pre-armed rollback record's synchronization boundary
- Before TcpConnection construction for a worker, TcpServer owns one
  worker-lifecycle rollback record. The record is allocated and linked while
  the local Socket guard still owns the fd; failure to commit that record
  therefore closes only the raw fd and creates no TcpConnection
- each worker rollback registry is bounded by the selected EventLoop's normal
  functor capacity. Registry exhaustion rejects while the Socket guard still
  owns the fd; queue saturation cannot create an unbounded cleanup payload
- After construction transfers the fd, the rollback record temporarily shares
  the TcpConnection with provisional base bookkeeping and the normal
  establishment functor. Queue/setup rejection first removes the base map,
  selector load, peer/admission deadline, and functor owners, then the worker
  lifecycle callback performs connectDestroyed and releases the final record
  reference on the owner thread
- Successful normal-queue admission changes the rollback record to awaiting
  owner establishment while the base map and accepted functor retain the
  connection. Successful owner establishment disarms and reclaims the record
  on that owner. Owner-establishment failure closes there, retains the record's
  final reference across base map/load/admission rollback, and releases that
  reference only after the base acknowledgement returns to the owner
- Connector transfers a connected fd exactly once at new-connection callback
  entry. The receiver owns cleanup from that point and must establish RAII
  before fallible work; Connector does not retain a second fd owner
- IOCP association preservation is not ownership of a raw SOCKET value:
  TcpClient records it only in the no-user-code handoff interval and rolls it
  back if the replacement Channel cannot register, so callback failure cannot
  leave a stale association for a reused numeric handle
- TcpClient's connected-fd handoff is transactional. Any exception before the
  replacement Channel is established clears provisional `connection_` and
  request ownership, forgets the IOCP numeric association, and closes the fd
  before Connector settles the failed callback generation
- TcpClient holds a closing connection until owner removal. Only its matching
  request may be retired there. A different admitted id belongs to the
  replacement, whether queued or already waiting on the owner
- A copied TcpClientControl owns only shared mailbox storage and a non-owning
  EventLoop lifecycle capability. It never owns TcpClient, Connector, a
  TcpConnection, or EventLoop
- TcpClient destruction closes that mailbox and detaches its lifecycle node on
  the owner loop. Handles may outlive the client and observe
  OwnerUnavailable without dereferencing released client storage
- CR0 keeps one timeout and one backoff slot per Connector. Retire each
  superseded registration before losing its id, even during quit. Backoff
  must not keep an otherwise idle Connector alive. A pending ConnectEx still
  owns its completion obligation through cancellation. Consume the packet,
  retire the channel and release the cancellation guard even when quit
  suppresses the decision.
  Between IOCP dequeue and consumer dispatch, preserve an in-progress
  cancellation's observer even if a metric callback stops or restarts it.
- Copied user callbacks and queued write notifications may outlive the
  facade. Client recovery observers retain only an original epoch and weak
  target across turns. Revoke before releasing a decoder, timer or request.
  A new connection inherits neither fragments nor outstanding requests.
- CR1 keeps a per-connection framer, one expected inbound frame and one
  owner deadline. Check the original connection on every callback, retire
  timer captures on settlement and release the client after callback return
  and connection removal. Verify both connection weak references and owner
  lifecycle nodes before stopping C. Each broadcast target owes one receipt.
- CR2 retains the TcpClient across transports. Discard the partial decoder
  and release the deadline capture on disconnect before accepting the next
  JOIN. Prove the old weak target expired. The coordinator owns both relay
  sockets and the listener. No logger callback borrows a client or keeps
  the diagnostic buffer beyond synchronous emission.
- CR3 retains only bounded, owned decoded values and original identities
  across logins. A client request is scoped by client, connection epoch,
  login and sequence. Retire it once before reusing a slot. A late result
  must not cancel the current timer. Existing retains the original socket
  and endpoint, while retiring the old binding and application captures.
- CR4 retains the same client instances across grants. Require old weak
  connection and deadline release before each explicit reconnect. M owns
  the pending JOIN set and the reserved resident outputs. Keep both original
  resident bindings and retire temporary transport, endpoint and session
  witnesses only after actual disconnect, index cleanup and weak expiry.
- CR5 retires each gateway on its original M after L retirement and both
  worker exits. Only a value copy of the old result and the shared stop
  outcome survive. The replacement must check the issuing instance before
  touching its indexes or spending its pending result. Controls may outlive
  client owners. No connection or loop reference may follow them.
- CR6 retains two original clients, their current bindings and constant
  counters. Discard per-read batch history on this route. Each temporary
  scenario must release all of its owners before the next heartbeat.
  Use bounded logging queues and replay one bounded scenario at a time.
- CR6.1 diagnostic counters retain no connection, session or thread handle.
  The installed consumer may reuse returned blocks within a temporary case.
  Its storage must balance calls and bytes, release every mapping after the
  temporary threads join and before the next ticket, and fail closed on an
  outstanding allocation. Persistent loop allocations stay on the system heap.
- CR6.2 observers own only their snapshots and query handles. Bind each
  lifetime to the child PID, thread ID and creation time. Close handles on
  success and failure. Never export virtual addresses or read page contents.
- CR6.3 lets the slow client retain a pattern and offset instead of a
  payload copy. It cannot retain borrowed callback data. The relay owns
  its complete receive buffer until forwarding finishes. Keep storage
  settlement and whole-process accounting independent of diagnostic labels.

## 8. Callback Exception State
- Exception records borrow no callback-owned storage; `std::exception_ptr`
  owns the captured exception for the duration of policy observation
- A callback-exception observer does not own or extend EventLoop lifetime
- TcpConnection remains owned by its existing shared lifecycle while callback
  failure converges through close/remove-before-destroy

## 9. TcpServer Admission State
- TcpServer owns admission counters, active-per-peer bookkeeping, bounded rate
  buckets, authentication deadline tokens, their DeadlineQueue, and its single
  driver/continuation TimerIds
- A rate bucket owns only a peer address value and finite attempt metadata; it
  never owns a connection or socket
- DeadlineQueue entries own only key/generation/deadline metadata. TcpServer's
  connection map remains the sole target lookup, and authentication, removal,
  stop, or destroy cancels the corresponding token/driver
- The server retires both authentication TimerIds on the base owner
  even during loop shutdown. No queued continuation may touch the server
  before checking its weak lifetime token
- Expiry before connection publication uses the committed owner establishment
  and rollback records. The base never closes the provisional socket or
  releases the final owner reference directly. It drops temporary references
  before metric re-entry and before unlocking an acknowledged rollback
- Rejected accepted sockets remain owned by TcpServer's local Socket guard and
  are closed exactly once before the callback returns
- Provisional accepted connections rejected after fd transfer are not released
  by the base callback. Their pre-armed worker rollback record owns exact-once
  close and final destruction; stop/join must wait until no armed record
  remains

## 9.1 TCP Output-Memory Budgets
- TcpConnection owns its per-connection pending-byte count and releases it
  together with every successfully reserved upper scope
- TcpServer owns one shared server budget and one shared budget identity per
  selected EventLoop; connections borrow those identities through shared
  ownership so accepted reservations can outlive base-map removal until the
  owner-loop write/close path releases them
- an optional process/global budget is caller-owned and may be shared by
  multiple TcpServer instances; no budget owns a server, EventLoop,
  TcpConnection, payload, callback, Buffer, or segment
- a reservation owns only an exact byte-accounting obligation. Later-scope
  rejection rolls back earlier scopes synchronously; accepted bytes release
  once after write completion or terminal discard
- on forced close each executor closure still holding output returns only its
  own bytes across all reserved scopes. After transfer, the owner releases
  progress and the remaining buffered suffix separately. Terminal cleanup
  leaves queued closures' reservations intact even if disconnect runs first

## 10. Cross-Layer Rule
- Lower reactor layers do not own higher business objects
- Higher layers may own reactor-layer wrappers, but their destruction path must respect thread/lifecycle rules

## 11. Metrics Ownership
- Callers share MetricsExporter ownership with recorder callbacks
- recorder callbacks own no EventLoop, connection, session, logic, broadcast,
  or transport object
- TaggedMetricsExporter owns immutable static label values and shares only its
  sink exporter
- MetricsSnapshot owns value copies and may outlive the exporter

## 11.1 Session, Pipeline, And Broadcast
- OL5 retains eight resident bindings and at most 34 temporary transport
  witnesses per wave. At most 32 temporary connections may coexist.
  Require both indexes and all temporary weak witnesses to expire before
  pruning. Keep only one eight-target broadcast in progress. M may own
  one immutable encoded 4 MiB reference response for the lifetime of
  this fixture. N borrows the bytes only on the posted send path. Retire
  them after both workers exit, before releasing the gateway.
- OL5.1 Windows join storage belongs to the standalone application.
  Allocate both slabs after resident admission. A slot remains in use
  until the object's actual deallocation, even after admissions close.
  Destroy backing storage only after draining and joining all loops and
  verifying zero live slots and requested bytes.
- OL4.1 diagnostic builds may keep fixed-size numeric page spans for the
  current bulk transfer only. Clear live identities at deallocation. Never
  dereference a retired range, export addresses or extend payload ownership.
- OL4 keeps fixed-size high-water counters on management. Copy only values
  into sample records. Neither the process sampler nor an earlier window
  may keep sockets, session views, gates, broadcasts or weak histories alive.
  The supervisor closes its own query handle on every exit path.
- OL3 retains at most nine temporary transport witnesses per phase. Release
  them after actual disconnect, both index removals and weak expiry. Hold
  at most one seed and one two-target broadcast progress record. Account
  for the rollback without returning the still-active seed reservation.
  Release both only after target metrics, progress and receipts reconcile.
- OL2 retains at most four temporary transport witnesses and two immutable
  delayed bindings per round. Actual disconnect releases client ownership
  immediately. Replay only original ids, verify both indexes and weak
  expiry, then erase all temporary identities before the next round.
  A new login after expiry or offline creates a fresh session.
- OL1 admits exactly two resident transports. Keep their identity and
  cumulative counters, no historical batch vectors, and at most one
  unsettled broadcast progress object. Verify both owner receipts, peer
  streams and zero reservations before releasing that object. Stream raw
  events to the supervisor. An unexpected third connection fails the run.
- An online checkpoint preserves current bindings, their connections and
  owner loops. Retire old transports by id, including timer captures and
  queued targets. Check weak expiry without retaining a strong probe.
  Idle owner budget identities and cumulative counts may remain. Only live
  tasks/bytes must clear. A continuous observer must evict settled history
  after reconciliation and report overflow instead of silently dropping it.
- SessionManager exclusively constructs and mutates PlayerSession
- Shared const PlayerSession views are owner-loop observations only;
  SessionBinding, SessionSnapshot and BroadcastTarget are the cross-loop value
  surfaces
- A SessionBinding shares only revocable generation state. It owns no
  SessionManager, PlayerSession, endpoint, EventLoop or business object
- Pipeline connection state owns pending-auth frames and one immutable current
  binding; queued commands own value copies of that binding
- Copy the old binding before replacement. The same PlayerSession view may
  reflect the new transport afterwards. Retire the old client by transport id
  only. A retained reply or plan owns its original target until settlement.
- The gateway retains cleanup responsibility for a rejected handoff. Retire
  the transport index on management even if its normal offline post failed.
  Only admitted session posts transfer an obligation to deliver a result.
- Gateway stop retains the logic owner through batch settlement, broadcast
  progress through terminal delivery or drop, and peer readers through the
  last admitted frame. Keep independent output budget and exit witnesses for
  teardown interrupted by server destruction. Never query a destroyed facade.
- Broadcast plans temporarily share endpoint/payload ownership. Dispatcher
  reservations own accounting obligations in owner-task -> owner-byte ->
  global-byte order until queue rollback or endpoint-loop task completion, and
  release exactly once in reverse order
- BroadcastDispatcher state owns immutable per-owner budget identities for its
  lifetime. A budget identity owns only atomic counters and never owns an
  EventLoop, executor, endpoint, payload, task, or callback
- PacketFramer exclusively owns its ring storage. Retention trim copies only
  its current logical bytes, preserves ring order, and releases the historical
  allocation without acquiring transport/session ownership

## 11.1.1 HP1 Packet View Prestudy Ownership

- the source Buffer exclusively owns its readable storage; the HP1 prototype
  receives only a synchronous borrowed span and never retains, retrieves,
  grows, trims, or releases Buffer storage
- `PacketView` owns nothing and expires when its current visitor returns. A
  copied view does not extend lifetime and may not cross a thread or suspension
- `PacketView::retain()` creates one `OwnedPacket` and copies the payload at
  most once. `OwnedPacket` exclusively owns those bytes, is move-only, and may
  later cross an owner boundary only through typed bounded admission
- `FrameVisitResult` is a value observation. Its consumed byte count transfers
  no storage ownership; only the Buffer owner may apply that count after the
  visitor stack has unwound
- the prototype owns only validated options, sticky fault state, and an active-
  visit guard. It owns no EventLoop, Buffer, connection, callback, queued work,
  retained payload, or shutdown obligation
- visitor exception, nested visit, reset rejection, protocol fault, and normal
  completion all leave zero retained view/packet state in the prototype
- the optional TCP receiver weakly observes its connection. Its caller or the
  connection context owns receiver state. An accepted continuation owns strong
  receiver/connection guards and borrows the stable Buffer object, never a
  readable payload span. Closing input admission discards unread bytes after
  the current visitor and retires every accepted continuation before settlement.

## 11.2 Runtime Profile A Ownership
- the caller owns and outlives the EventLoop and non-installed
  `SingleLoopInlineEvent` Profile object
- TcpConnection context owns one finite Profile connection state; that state
  owns its PacketFramer and shared TransportEndpoint and is released on the
  connection owner thread
- a queued same-owner continuation retains only that connection state and
  rechecks both callback admission and closing state before use
- the shared callback gate may outlive the Profile stack frame but revocation
  permanently removes permission to invoke the handler or send a reply
- stop revokes handler admission before delegating TcpServer connection drain;
  accepted callback frames finish or become terminal, never move to another
  owner and never survive as an unbounded queue

## 11.3 Runtime Profile B Ownership
- the caller owns the base accept EventLoop, distinct logic EventLoop, and
  non-installed `MultiIoQueuedEvent`; both loops outlive Profile stop and
  destruction
- each TcpConnection context owns one network-owner PacketFramer and shares one
  finite route record containing an immutable endpoint/executor plus atomic
  current generation; disconnect revokes generation before releasing context
- the Profile shared state owns GameCommandQueue, handler, fixed metric
  histograms, route registry, drain gate, and logic-stop promise; queued
  callbacks retain shared state but no Profile object or raw EventLoop pointer
- GameCommand values own copied immutable payload and route identity/generation;
  they own no TcpConnection, EventLoop, endpoint, or mutable game state
- route registry lookup temporarily shares the route only long enough to
  revalidate before/after logic callback and again on the connection owner
- stop first revokes Profile admission and route generations, then closes and
  discards the bounded queue, requests route close, and delegates TcpServer
  drain; the logic-stop promise is fulfilled only after scheduled/in-flight
  drain callbacks can no longer invoke the handler
- an accepted owner-output post temporarily retains route plus encoded bytes;
  generation failure drops output without reaching a replacement connection

### 11.3.1 HP2 SPSC Mailbox Prestudy Ownership

- each mailbox owns one fixed slot array, producer cursor publication,
  consumer cursor publication, finite metrics, and exactly the live values
  between head and tail; it owns no EventLoop, route, connection, or handler
- one producer handle shares finite generation/control state but no owner-loop
  mutation authority. Detach revokes its generation before source replacement;
  stale handles cannot address replacement storage
- an Accepted slot owns one `DataPlaneCommand<OwnedPacket>` until the consumer
  moves it into its callback frame. Normal processing or explicit cancellation
  destroys it exactly once and increments one terminal counter
- HP1 `OwnedPacket` exclusively owns payload bytes across the domain boundary;
  PacketView never enters mailbox storage and the mailbox performs no payload
  copy
- the notification-pending bit owns only one scheduling obligation for a
  non-empty burst. It owns no message, callback, EventLoop task, or payload
- begin-stop revokes admission but retains all Accepted slot obligations.
  Finalization requires zero active producer calls, empty storage, a clear
  notification bit, and `accepted == processed + cancelled`

## 11.4 Runtime Profile C Ownership
- the caller owns and outlives the base EventLoop, logic EventLoop, and
  non-installed `MultiIoDedicatedFixedTick`; the logic loop remains alive until
  Profile destruction retires its cadence
- TcpConnection context owns the network-owner PacketFramer and shares one
  generation-revocable route containing endpoint plus owner executor
- Profile shared state owns GameCommandQueue, immutable options/handler, route
  registry, fixed histograms, cadence accounting, and logic-stop promise; the
  logic EventLoop owns TimerQueue metadata and callback execution
- the repeating timer callback may retain shared state only until stop cancels
  the timer or an inactive callback self-retires after rejected cancellation
  admission; neither TimerId nor shared state owns the caller's EventLoop
- each drained GameCommand is committed to the current tick; stop cancels and
  counts queued backlog, waits for the committed callback frame, and never
  transfers that frame to another owner
- accepted owner-output posts own encoded bytes and route temporarily; stop or
  disconnect generation revocation makes them stale before endpoint mutation

## 11.5 Runtime Profile D Ownership
- the caller owns and outlives the base EventLoop, every logic EventLoop, and
  non-installed `MultiIoShardedHybrid`; each unique logic loop owns exactly one
  cell for the immutable Profile lifetime
- TcpConnection context owns one network-owner PacketFramer and shares one
  generation-revocable route containing endpoint plus owner executor; selecting
  another cell transfers no transport ownership
- Profile shared state owns immutable policies/router/handler, route registry,
  aggregate metrics/logic-stop promise, and a finite vector of cells; each cell
  owns its bounded FIFO, sequence counter, executor, timer, and callback state
- queued commands own copied payload and shard key plus route identity/
  generation; they own no endpoint, TcpConnection, EventLoop, or mutable game
  state
- accepted cell callbacks retain shared Profile/cell state only through their
  committed frame; owner-output posts temporarily retain route plus encoded
  bytes and become stale after stop/disconnect revocation
- stop revokes Profile/routes before closing every cell queue, requests timer
  retirement on each cell owner, waits for committed drains/ticks, and fulfills
  one aggregate logic future only after all cells are retired

## 12. Destruction Rule
- Destruction of lifecycle-sensitive objects must not violate owner-thread assumptions
- “remove before destroy” must be enforced where registration exists
- No object should remain registered in Poller after its effective destruction path begins

## 13. Forbidden
- Implicit transfer through raw pointer handoff with no documented owner
- Shared ownership used as a substitute for lifecycle design
- Poller owning Channel
- Channel owning EventLoop
- A stale Channel remove erasing another Channel that reused the same fd
- A control-source callback capturing an owner whose lifetime is not protected
  through explicit unregister or revocable observation
- Releasing a lifecycle callback target immediately after detach request while
  a committed notification/callback frame still owns that generation
- Letting an explicit TcpServer stop join a worker before its
  BaseReleased/worker-ack generation has converged, or destroying a server
  without transferring remaining cleanup to the connection owners

## 14. Fault and Endurance Evidence
- each fault cycle owns and closes every raw client socket it creates
- TcpServer retains ownership of accepted sockets and graceful-stop state
- the endurance supervisor owns the child-process handle, captured log,
  checkpoint, and final evidence; heartbeats copy values and own no runtime
  networking object
# KCP-C1 ownership boundary

Reserve a full fixed engine arena before session admission. Catch allocator
exhaustion at the private C++ upstream boundary and discard the whole slab;
never traverse upstream lists after an interrupted mutation. Weak session
handles/posts/timers observe an active lease. Commit ACK dispositions before
callbacks, release pending budgets before each terminal callback, and retain
closing records until their original UDP peer's native completions retire.
Message/ACK callbacks may stop, quit, throw or release the final wrapper; the
dispatch lease survives and subsequent internal timeout seals respect local
stop. Already committed ACKs still terminate as Acknowledged.
