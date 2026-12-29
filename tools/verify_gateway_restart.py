# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Replay the two distinct CR5 gateway lifetimes and their no-listener gap."""

from pathlib import Path
import re

from verify_gateway_client import verify_evidence
from verify_gateway_online import file_digest
from verify_gateway_traces import require


def order(*indices: int) -> None:
    require(all(a < b for a, b in zip(indices, indices[1:])), f"wrong restart order {indices}")


def one(rows: list[str], prefix: str) -> int:
    matches = [i for i, line in enumerate(rows) if line.startswith(prefix)]
    require(len(matches) == 1, f"expected one {prefix}")
    return matches[0]


def number(rows: list[str], prefix: str, key: str = "thread") -> int:
    found = re.search(fr" {key}=([1-9]\d*)\b", rows[one(rows, prefix)])
    require(found, f"missing {key} at {prefix}")
    return int(found[1])


def retirement(owner: str) -> str:
    return f"cr5 retired owner={owner} phase=Shutdown nodes=0 queued=0 timer_callbacks=0 exceptions=0"


def gap(rows: list[str], continuing: int) -> None:
    owner = number(rows, "cr5 failed attempt=1 ")
    require(owner != continuing, "backoff ran on continuing client owner")
    elapsed = re.fullmatch(r"cr5 backoff delay_ms=500 elapsed_ms=(0|[1-9]\d{0,2})", rows[one(rows, "cr5 backoff ")])
    require(elapsed and int(elapsed[1]) < 500, "stop outside backoff")
    expected = [f"cr5 failed attempt=1 thread={owner}",
                f"cr5 window owner=Y first=backoff second=connect thread={owner}",
                "cr5 stops owner=Y accepted=4", elapsed[0], "cr5 sealed owner=Y quit=2 shutdown=4"]
    # An already ready socket error can precede lifecycle dispatch in the
    # quiescing poll. This is a native diagnostic, never a terminal callback.
    if len(rows) == 8:
        expected.append(f"cr5 failed attempt=2 thread={owner}")
    require(rows == expected + [retirement("Y"), "cr5 joined owner=Y unavailable=4"], "bad gap or late publication")


def gateway(rows: list[str], instance: int, port: int, c: int) -> None:
    old = instance == 1
    players = ("alice", "bob", "work", "pending") if old else ("alice",)

    def actor(stage: str) -> int:
        matches = {int(match[1]) for row in rows if (match := re.match(stage + r" thread=([1-9]\d*) ", row))}
        require(len(matches) == 1, f"missing or migrated {stage}")
        return matches.pop()

    m, logic = actor("bound"), actor("handler")
    x = number(rows, "cr5 window owner=X ") if old else None
    workers = {i: number(rows, f"cr5 accepted transport={i} ") for i in range(1, len(players)+1)}
    require(len(set(workers.values())) == (2 if old else 1) and
            len({c, m, logic, x, *workers.values()}) == (6 if old else 5), "wrong owner partition")
    start = f"cr5 listen instance={instance} port={port}"
    require(rows[0] == start and 0 < port <= 65535, "wrong listener")
    remaining = set(range(1, len(rows)))

    def event(line: str) -> int:
        hits = [i for i in remaining if rows[i] == line]
        require(len(hits) == 1, f"G{instance} expected exactly one {line}")
        remaining.remove(hits[0])
        return hits[0]

    def record(stage: str, tid: int, key: int, request: int = 0, size: int = 0) -> int:
        return event(f"{stage} thread={tid} session={key} transport={key} generation={key} request={request} bytes={size}")

    def frame(action: str, player: str, index: int, payload: str) -> int:
        return event(f"cr5 {action} player={player} epoch={instance} frame={index} bytes={len(payload)+4} payload={payload}")

    def read(key: int, payload: str, after: int, before: int) -> None:
        # Network reads may split anywhere and may precede the client-side
        # send log. Each stream has at most one outstanding frame.
        fragments = [(i, int(match[1])) for i in sorted(remaining) if after < i < before and
                     (match := re.fullmatch(fr"read transport={key} bytes=([1-9]\d*)", rows[i]))]
        require(sum(n for _, n in fragments) == len(payload) + 4, "missing or excess wire input")
        remaining.difference_update(i for i, _ in fragments)

    closes = {}

    def closed(player: str, reason: str, after: int) -> int:
        down = event(f"cr5 down player={player} epoch={instance}")
        end = event(f"cr5 closed player={player} epoch={instance} reason={reason}")
        order(after, down, end)
        closes[player] = (down, end)
        if old and player == "alice":
            order(down, event("cr5 lost player=alice epoch=1 frame=2 timers=0"), end)
        return end

    previous = 0 if old else event("cr5 grant instance=2 old=0 bob=0 alice=1")
    ports = set()
    receipts, writes = {}, []
    for key, player in enumerate(players, 1):
        prefix = f"cr5 up player={player} epoch={instance} "
        local = number(rows, prefix, "port")
        require(0 < local <= 65535 and local != port and local not in ports, "invalid live client port")
        ports.add(local)
        up = event(f"{prefix}port={local} server={port} thread={c if key < 3 else x}")
        accept = event(f"cr5 accepted transport={key} port={local} thread={workers[key]}")
        sent = frame("sent", player, 1, "JOIN " + player)
        order(previous, up, sent)
        order(previous, accept)
        started = max(up, accept)
        if player == "pending":
            waiting = event("cr5 waiting player=pending transport=4 timers=1")
            read(key, "JOIN pending", started, waiting)
            previous = max(sent, waiting)
            continue
        bound = record("bound", m, key)
        read(key, "JOIN " + player, started, bound)
        reply = "JOINED " + player
        writes.append(record("send-accepted", workers[key], key, 0, len(reply)+4))
        previous = receipts[player] = frame("received", player, 1, reply)
        order(bound, writes[-1])
        order(max(sent, bound), previous)

    def command(key: int, request: int, payload: str, after: int, activity: int = 0) -> tuple[int, int]:
        player = players[key-1]
        sent = frame("sent", player, 2 if old else request+1, payload)
        posted = event(f"cr5 command player={player} transport={key} request={request} activity={activity} payload={payload}")
        # The client may log receipt before N logs send acceptance. That N
        # must return from the send task before its next read on this stream.
        read(key, payload, max(after, writes[key-1]), posted)
        admitted = record("admitted", m, key, request, len(payload))
        handled = record("handler", logic, key, request, len(payload))
        result = record("output", m, key, request, len(payload)+6)
        order(after, sent)
        order(posted, admitted, result)
        order(posted, handled, result)
        return sent, result

    echo, output = command(1, 1, "ECHO alice/1", receipts["work" if old else "alice"])
    stopped = event("logic accepted=2 handled=2 rejectedStale=0 droppedStale=0")
    empty = event("budget final owners=0 tasks=0 bytes=0")
    if old:
        work, result = command(3, 2, "ECHO work/1", max(echo, output))
        order(work, one(rows, "cr5 up player=pending "))
        order(work, one(rows, "cr5 accepted transport=4 "))
        window = event(f"cr5 window owner=X first=request second=binding thread={x}")
        revoke = event("cr5 revoke replies=2 binding=1 stale=1 timers=0 online=0")
        order(max(previous, result, *writes), window, event("cr5 stops owner=X accepted=4"),
              record("management-drop", m, 1, 1, 18), record("management-drop", m, 3, 2, 17), revoke, stopped)
        draining = event("cr5 draining instance=1 repeated=1 ready=0")
        order(stopped, draining)
        a = closed("alice", "PeerEof", revoke)
        b = closed("bob", "PeerEof", revoke)
        seal = event("cr5 sealed owner=X quit=2 shutdown=4")
        order(max(a, b, draining), event("cr5 cancelled player=work epoch=1 frame=2 timers=0"),
              event("cr5 cancelled player=pending epoch=1 frame=1 timers=0"), seal)
        w = closed("work", "ForcedShutdown", seal)
        p = closed("pending", "ForcedShutdown", seal)
        for left, right in (("alice", "bob"), ("work", "pending")):
            first, second = sorted((closes[left], closes[right]))
            order(first[1], second[0])
        order(max(w, p), event(retirement("X")), event("cr5 joined owner=X unavailable=4"), empty)
        for key in workers:
            order(revoke if key < 3 else seal,
                  event(f"cr5 server-down transport={key} reason=GracefulShutdown"), empty)
        totals = "owners=4 peers=4 bound=3 commands=2 unicasts=3 broadcasts=0 cancelled=1 stale=1 Drained remaining=0"
    else:
        fresh = record("cr5 fresh", m, 1, 1, 18)
        order(max(output, echo, *writes), event("session clock=100ms expired=0 online=1"),
              event("cr5 stale instance=1 session=1 transport=1 generation=1 request=1 heartbeat=0 offline=0 reply=0"),
              fresh)
        written = record("send-accepted", workers[1], 1, 1, 22)
        order(fresh, written)
        received = frame("received", "alice", 2, "REPLY ECHO alice/1")
        order(max(echo, fresh), received)
        horizon = event("cr5 horizon ms=550 online=1")
        order(max(written, received, *writes), record("resident", m, 1),
              event("online live=1 retired=0 commands=1 broadcasts=0 cancelled=0 pending=0 bytes=0 timers=0"), horizon)
        ping, result = command(1, 2, "PING alice/2/2", horizon, 100)
        final = record("send-accepted", workers[1], 1, 2, 24)
        closing = event("cr5 closing player=alice epoch=2")
        order(max(ping, result), frame("received", "alice", 3, "REPLY PING alice/2/2"), closing)
        end = closed("alice", "GracefulShutdown", closing)
        released = event("cr5 released owner=C clients=2 timers=0 weak=0")
        order(end, released)
        peer = record("peer-eof", m, 1)
        order(result, final, peer)
        order(closing, peer)
        order(max(peer, released), event("online live=0 retired=1 commands=2 broadcasts=0 cancelled=0 pending=0 bytes=0 timers=0"),
              event("stop admitted live=0 outstanding=0 revokedReply=0"), stopped, empty)
        totals = "owners=4 peers=1 bound=1 commands=2 unicasts=3 broadcasts=0 cancelled=0 stale=0 Drained remaining=0"
    drained = event(f"cr5 drain instance={instance} observers=3 initial={4 if old else 0} forced=0 workerExits=2 joined=2")
    order(empty, event(totals), drained)
    require(not remaining and drained == len(rows)-1, "extra or incomplete gateway work")


def verify_restart(text: str, pid: int) -> None:
    rows = text.splitlines()
    require(100 <= len(rows) <= 300 and all(0 < len(row) <= 240 for row in rows), "invalid restart trace")
    require(rows[0] == f"cr5 start pid={pid}" and rows[-2:] == [
        "cr5 independent original=4 replacement=0", f"cr5 finished pid={pid}"], "wrong process or stop identity")
    first = one(rows, "cr5 drain instance=1 ")
    second = one(rows, "cr5 listen instance=2 ")
    order(1, first, second, len(rows)-3)
    port = number(rows, "cr5 listen instance=1 ", "port")
    c = number(rows, "cr5 up player=alice epoch=1 ")
    gateway(rows[1:first+1], 1, port, c)
    gap(rows[first+1:second], c)
    gateway(rows[second:-2], 2, port, c)


def verify_diagnostics(trace: str, lines: list[bytes]) -> None:
    native = [re.match(rb"E\d{4} \d\d:\d\d:\d\d\.\d{3} (\d+) Connector\.cc:\d+\] "
                       rb"Connector::handle(?:Error|Write) SO_ERROR = \d+: ", line) for line in lines]
    require(len(lines) == trace.count("cr5 failed attempt=") and all(native) and
            len({match[1] for match in native}) == 1, "missing or unexpected native diagnostics")


def verify_restart_evidence(directory: Path) -> dict:
    result = verify_evidence(directory, "CR5", verify_restart)
    for index, run in enumerate(result["runs"], 1):
        errors = directory / f"{index:03}.err"
        require(errors.is_file() and file_digest(errors) == run.get("stderr_sha256"), "changed diagnostics")
        verify_diagnostics(errors.with_suffix(".log").read_text(encoding="utf-8"), errors.read_bytes().splitlines())
    return result
