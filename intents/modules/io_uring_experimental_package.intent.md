---
status: active
target: GameNet::experimental_io_uring
migration_source: native
promote_gate: none
artifact_kind: installed-library
migration_mode: native
source_commit: none
source_paths: none
---

# Module Intent: io_uring Experimental Package Surface

## 1. Intent

IOE-X15 turns the already proven Linux io_uring Server/Client composition into
an explicitly requested experimental package component. It changes artifact
reachability, not the production backend model: Linux production remains
epoll, Windows production remains IOCP, and no stable backend selector or
automatic io_uring choice is introduced.

## 2. Public Experimental Contract

- `GAMENET_ENABLE_EXPERIMENTAL` remains `OFF` by default and remains rejected
  on non-Linux systems.
- A Linux build with the option enabled installs the static target as
  `GameNet::experimental_io_uring` and installs only the header closure needed
  by `IoUringTcpServer` and `IoUringTcpClient` under
  `include/gamenet/experimental/io_uring/`.
- A consumer requests the component explicitly with
  `find_package(GameNetCore REQUIRED COMPONENTS experimental_io_uring)`.
  Requesting it from a default package fails at configure time; it never falls
  back to `GameNet::core` or silently selects epoll.
- The component is experimental and pre-1.0. It has an independent manifest,
  version note, header fingerprints, and compatibility policy. Its target and
  headers do not enter `api/public_api_manifest.json` or the stable v0.3
  compatibility decision.
- The installed surface exports no source-private proof-only
  `IoUringTcpConnectionDriver` or multi-owner composition façade. Those remain
  build-tree implementation/test assets.

## 3. Threading and Lifecycle

- Installation creates no new execution domain. Each Server or Client and its
  Engine, Pump, Hub, Adapter, connection state, lifecycle transitions,
  callbacks, observations, stop publication, and destruction remain on the
  caller-supplied EventLoop owner.
- Connection callbacks may re-enter the same owner-safe lifecycle methods
  already proven by IOE-X11–X14. Re-entry must revalidate phase and exact
  identity/generation before continuing.
- Server/Client configuration, lifecycle, observation, and destruction remain
  owner-only. Only an established connection Adapter retains the existing
  bounded foreign `trySend`, `tryShutdown`, and `tryForceClose` admission.
- The consumer owns and outlives the EventLoop and façade. The façade owns its
  source-private composition and releases it only after the existing physical
  final-drain summary is ready.

### Owner-callback Send batching

On a Running Pump with an SQ capacity greater than one, the EventLoop owner may
stage one accepted Send within a completion consumer. The next accepted
operation flushes the staged Send with the new submission. A consumer return
or contained exception flushes any staged Send within that dispatch. A
cancellation first flushes the staged target so Engine cancellation observes
its submitted identity. Send uses immediate commit outside the consumer, on a
one-entry SQ, and when the Pump is quiescing.
If the kernel accepts only part of a batch, the Pump retries the remaining
entries while submission makes progress. An error or no progress activates
the existing quiesce and drain path.

The Pump owns the staging flag on the EventLoop thread. The Engine owns the
accepted operation's payload and lease through target completion and notice
retirement. Consumers may re-enter submission, cancel, and quiesce on the
owner. The Adapter marshals accepted foreign commands through its existing
bounded owner-loop entry.

`tests/contract/io_engine/test_io_uring_event_loop_pump.cpp` verifies immediate
non-callback progress, Send with and without Recv re-arm, immediate cancellation
of a re-armed Recv, multiple submissions, contained exceptions, cancellation of
Send, quiesce, and SQ capacity one. The installed consumer exercises byte-exact
echo and accepted-output retirement during slow-reader shutdown.

### Repeated submission failure

An interrupted enter retries inline for at most eight total attempts. A
successful retry retains normal admission. Exhaustion, another native error
or a zero-progress submission seals Pump admission. Only the prefix consumed
by the kernel may leave the pending queue. Repeated failures
must retain the remaining targets, cancellation requests and leases. The
owner must still deliver completed targets and dispatch unrelated ready I/O,
timers and accepted functors while its EventLoop is Running. A reentrant quit
keeps the stop future pending until physical drain. Recovery delivers one
terminal notice per accepted
identity and publishes `DrainedAfterFailure` once. Permanent lack of progress
does not grant permission to discard work or report a successful stop.
After immediate recovery fails, the owner defers retries through the existing
lifecycle participant. The Pump never sleeps or waits for a kernel completion.

`tests/contract/io_engine/test_io_uring_zero_progress_probe.cpp` checks these
boundaries on a real Linux ring with submission faults confined to the test.

### Fixed submission and notice queues

The owner allocates both queues during Engine construction. Target and cancel
SQEs share a FIFO sized to the actual SQ capacity returned by the kernel.
Admission checks both capacities before reserving an SQE. A full SQ or FIFO
returns `SubmissionQueueFull`. Publication records the encoded identity before
advancing the SQ tail. A flush removes only the submitted prefix.

The terminal FIFO has `maxOperations` entries. Each active target already
reserves room for its notice through its operation slot. A cancel CQE uses
no notice entry. Taking a notice transfers its payload, lease and any accepted
socket to the caller. Neither FIFO allocates storage after construction,
including during cancellation, wraparound and shutdown. Payload preparation
and error reporting have separate allocation requirements.

Target and cancellation CQEs together can exceed the mapped CQ. When the
kernel signals overflow, the owner returns consumed CQ space and requests a
nonblocking refill without submitting pending SQEs. The next batch keeps the
same completion budget, including during shutdown.

### Operation slot allocation

The Engine keeps a fixed free-slot chain on its EventLoop owner. Successful
admission removes one slot after reserving a native SQE. The exact target
generation is reserved while active and while its terminal notice is queued.
Only taking that notice returns the slot to the chain. Rejected admission
leaves the free chain intact, and a cancel CQE settles the cancel request.

The taken notice owns the payload and optional lease through consumer return.
An owner callback can submit a new generation or cancel an active operation.
Foreign requests use the Adapter's bounded owner-loop entry.

`tests/contract/io_engine/test_io_uring_completion_engine.cpp` verifies full
capacity, queued-notice retention, repeated generation reuse, stale cancellation
rejection, lease lifetime, and final drain.

### Hub Send storage and progress

On the EventLoop owner, an idle route may submit a segment that fits one
operation directly to the Pump. The Engine copies the payload synchronously,
even when the Pump defers the flush. The Hub charges the full segment and
bytes through completion. It retains no caller view. The Send notice owns
the full submitted bytes, including any unsent suffix after a short write.
The owner resubmits that suffix before returning the notice. Queued and
multi-operation segments keep their own storage and advance a cursor.

Output progress may re-enter send, graceful shutdown or close. Appends stay
behind any unsent prefix. Close discards only unsubmitted output and waits
for a new active Send admitted by the callback. Foreign sends still cross
the bounded Adapter queue. No socket option or native Send flags change.

`tests/contract/io_engine/test_io_uring_tcp_connection_hub.cpp` covers short
writes, FIFO, reentrant close and byte accounting. The Engine contract in
`tests/contract/io_engine/test_io_uring_completion_engine.cpp` checks the
owned byte limit, notice lifetime and payload preservation.

### Hub close retirement scan

The EventLoop owner tracks routes in `Closing`. Only the first transition into
`Closing` increments the count, and retirement decrements it before publishing
the close callback. The Hub skips its normal retirement scan when the count is
zero and stops the current scan once retirement returns with no closing routes.
It rechecks the count after callbacks, so a callback that closes a lower slot
or a replacement generation remains eligible for the same retirement process.
Retirement of a closing route still waits for its target terminals. A callback
that starts aggregate stop leaves remaining routes to the physical Pump drain.

The Hub owns route, socket, operation and accepted-output retirement through the
existing Pump drain. Owner callbacks may re-enter to close a neighbor or admit
and close a replacement generation. Foreign requests continue through the
Adapter's bounded owner-loop entry.

`tests/contract/io_engine/test_io_uring_tcp_connection_hub.cpp` verifies reentrant
close and generation reuse, synchronous retirement of an already-ready lower
slot, callback-initiated aggregate stop, repeated close, and aggregate EventLoop
quit. The installed slow-reader consumer verifies accepted-byte delivery and
final drain.

## 4. Failure and Compatibility Boundary

- Missing component, non-Linux enablement, absent target/header, invalid
  option, package-version mismatch, and consumer build/run failure are explicit
  gate failures.
- Default Linux and all Windows install trees must contain no experimental
  target, library, header, or component-success marker.
- Experimental installation does not authorize multishot operations,
  provided-buffer rings, registered/fixed files, zero-copy Send, SQPOLL, TLS,
  framing, DNS, game/business state, production backend replacement, or a
  stable public selector.
- No performance, capacity, or promotion claim is implied by packaging the
  previously verified implementation.

## 5. Verification

- `tests/cmake/test_experimental_io_uring_install_contract.py`
- `tests/api/test_experimental_io_uring_api_manifest.py`

## 6. HP8 Review Boundary

HP8 records `DEFER` for additional backend work. No comparable post-HP1-HP6
production data path or clean HP0 Linux/Windows ledger exists, so multishot
accept/recv, provided buffers, registered files, send bundles and SQPOLL remain
separate unstarted experiments. Existing IOE-X1-X15 packaging and explicit
Linux opt-in behavior are unchanged; there is no default selector or promotion.
