# NS5 TCP lifecycle and source compatibility review

## Decision

The 0.3 source compatibility commitment is preserved. Rebuild consumers against
the updated library and headers together. The private layouts of
`TcpConnection` and `TcpServer` changed. No binary compatibility claim is made.

The annotated tag `api-r1-ns5-reviewed-surface` identifies the implementation
checkpoint `ee0368e6ac8e7693740d864b9ab2d4cd2d8d065f`. It is a local review
checkpoint. Any checkout that verifies this review needs the tag and its Git
history. The release version remains 0.3.1.

| Check | Result |
| --- | --- |
| [Prior reviewed snapshot](../../api/baselines/v0.3.0-perf-r1-reviewed.json) | `6b292156e3e94d3389e9f3b8513445e7eb4ab541` |
| [Comparison with prior snapshot](ns5-public-api-diff.json) | Two stable header fingerprints changed. Other additions are provisional. |
| [NS5 reviewed snapshot](../../api/baselines/v0.3.1-ns5-reviewed.json) | Bound to the checked-in TCP headers, installed target set and version at the NS5 checkpoint |
| [Current comparison](ns5-public-api-compatibility-diff.json) | No changes, no pending compatibility decision |

The independent lifecycle reviewer examined the NS1–NS4 implementation and
tests before the follow-up repairs. The implementation author reviewed the
follow-up changes and made this source compatibility decision.
`tests/api/test_public_api_manifest.py` checks the tag, its commit, every stable
fingerprint and the public declarations in all three TCP headers at the two
reviewed commits. The Git inventory also accounts separately for the
experimental io_uring component through its own manifest at that commit.

## Behavior visible to applications

- The base loop owns service startup, admission and the connection map.
  Initialization can request stop. A failed initializer releases its slots and
  settles that attempt before a retry. An unpublished connection can be
  withdrawn on stop or authentication timeout without publishing a connected
  callback.
- The connection loop owns establishment, terminal callbacks and final
  retirement. Authentication posts carry weak identity. Reentrant admission
  observers cannot keep a closed worker connection alive on the base loop.
  Context release precedes the worker acknowledgement and runs outside the
  participant lock.
- An observer of an immediate stop waits for worker acknowledgement and join.
  A new graceful observer inside destruction receives `ServerDestroyed`.
  The base loop must outlive the server and finish outstanding IOCP cancellation.
- Force-close cancels queued output when observed by the owner. Outstanding
  writes can still retire. Each output reservation settles once. A throwing
  terminal observer cannot keep a lifecycle slot attached.
- A client reconnect requested during closing can publish one replacement.
  Use one control path for operations that require ordering. Keep callback
  captures valid through pending notifications and await service stop before
  quitting its base loop.

## Verification

The direct regression targets are listed in the
[TCP server](../../intents/modules/tcp_server.intent.md),
[TCP connection](../../intents/modules/tcp_connection.intent.md) and
[TCP client](../../intents/modules/tcp_client.intent.md) contracts.
Both Windows IOCP and WSL Ubuntu epoll passed all 141 default Release tests
and both installed consumers at the implementation checkpoint.
The subsequent runtime profile fixture change shares one bounded first-write
loop across the four profiles and their integration test. It leaves the
library, timeout values and API baseline unchanged.
