# Profile B owner batching study

This is a Linux loopback diagnostic built only by the experiment script.
It uses the existing mutex queue, endpoints, generation checks, budgets and
callback executor. Keep the registered workload, default build, installed
headers and epoll/IOCP policy unchanged. No HP milestone or production
backend decision follows from these development runs.

## Invariants before implementation

- The logic owner still posts one encoded output per command. After each
  accepted post it publishes a per-route count. A rejection revokes the
  route and closes it through the existing path. No extra task is posted.
- Each generation owns one fixed 64-frame, 32 KiB staging area, plus
  timestamps. Only the connection's I/O owner can append, flush or discard.
  It can retain a frame only when a later same-route callback has already
  been accepted. An owner racing publication sends sooner. The tail has
  no timer and no dependency on future traffic.
- Flush before exceeding either bound, at each bound, at a normal close
  and on the last known output. A single larger frame uses direct send.
  Validate generation and admission before sending. Use the real endpoint
  for the aggregate, which may reject a batch earlier than separate frames.
  No retry on overload. Preserve per-frame acceptance and handoff counts.
- Network callbacks can re-enter disconnect on send or close. Detach the
  pending count before send. Ordinary posted output callbacks never recurse
  inline. Disconnect or a stale callback discards pending frames on the
  owner. Stop revokes admission, drains both futures and releases routes.
- Run test_batch.cpp for deterministic bounds, order, early publication,
  close, revocation, refusal and zero residue. Relink the existing
  tests/contract/runtime_model/test_network_logic_split_profile.cpp against
  the candidate for actual worker ownership, order, saturation, recovery
  and pending-handler shutdown. Validate every complete benchmark document
  and require 20,000 replies and 40,000 cross-domain handoffs.

## Comparison

Default, server TCP_NODELAY, bounded owner batching and both together.
Time from logic completion to the endpoint submission attempt includes
staging delay. Keep individual timestamps. Compare positive sends, observed
server data segments, client first-to-last read gaps, throughput, handoff
P99, queue age and shutdown. Retain the original busy-retry client in all
arms and distinguish sampled and plain timing builds.
