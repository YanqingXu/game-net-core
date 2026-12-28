# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Replay the OL2 socket, generation, command and cleanup evidence one round at a time."""

from __future__ import annotations

import argparse
from collections import Counter, defaultdict
from collections.abc import Iterable, Iterator
from pathlib import Path
import re

from verify_gateway_online import OWNERS, check_command_order, file_digest, take, verified_identity
from verify_gateway_traces import TraceError, require

BOUND = re.compile(r"bound thread=(\d+) session=(\d+) transport=(\d+) generation=(\d+) request=0 bytes=0")
CONNECTED = re.compile(r"ol connected=(\d+) owner=(\d+)")


def section(lines: Iterator[str]) -> list[str]:
    # Even the 40 additional idle probes fragmented one byte per read fit.
    records = []
    for _ in range(2048):
        row = take(lines)
        records.append(row)
        if row.startswith("online "):
            return records
    raise TraceError("churn record limit exceeded")


class Ledger:
    def __init__(self, initial: list[str], port: str):
        owners = OWNERS.fullmatch(initial[-4]) if len(initial) >= 4 else None
        require(owners and owners[5] == port and len(set(owners.groups()[:4])) == 4, "invalid initial owners")
        self.owners = owners
        self.network = {1: owners[3], 2: owners[4]}
        self.bindings = {}
        self.sequences = Counter()
        self.commands = self.elapsed = self.age = self.last_session = self.last_generation = 0
        self.reconcile(initial, 0, 0)

    def reconcile(self, rows: list[str], n: int, reset: int) -> None:
        a = 4 * n - 1
        b, c, d = a + 1, a + 2, a + 3
        idle = n > 0 and (n - 1) % 25 == 0
        new = (a, b, c, d) if n else (1, 2)
        expected = []
        receipts = defaultdict(list)
        sizes = Counter()
        connected, bound = [], []
        for line in rows:
            if match := CONNECTED.fullmatch(line):
                peer = int(match[1])
                require(peer in new and match[2] in self.owners.groups()[2:4], "foreign transport or worker")
                if n:
                    self.network[peer] = match[2]
                require(match[2] == self.network[peer], "wrong resident worker")
                connected.append(peer)
                expected.append(line)
            if match := BOUND.fullmatch(line):
                sid, peer, gen = map(int, match.groups()[1:])
                require(peer in new and connected and connected[-1] == peer, "binding without connection")
                if n and peer in (b, c):
                    require(sid == self.last_session, "changed session during rebind")
                else:
                    require(sid > self.last_session, "reused retired session")
                require(gen > self.last_generation, "reused generation")
                self.last_session, self.last_generation = sid, gen
                self.bindings[peer] = (sid, gen)
                bound.append(peer)
        require(tuple(connected) == tuple(bound) == new, "incorrect connection or binding sequence")

        def event(stage: str, peer: int, request: int = 0, size: int = 0) -> str:
            owner = self.owners[1]
            if stage in ("handler", "handler-return-revoked"):
                owner = self.owners[2]
            if stage == "send-accepted":
                owner = self.network[peer]
            sid, gen = self.bindings[peer]
            return (f"{stage} thread={owner} session={sid} transport={peer} "
                    f"generation={gen} request={request} bytes={size}")

        def received(peer: int, text: str) -> str:
            self.sequences[peer] += 1
            row = f"peer received {text} peer={peer} sequence={self.sequences[peer]}"
            receipts[peer].append(row)
            return row

        def command(peer: int, value: str) -> None:
            self.commands += 1
            k, size = self.commands, len(value)
            sizes[peer] += size + 4
            if value.startswith("PING "):
                expected.append(event("heartbeat", peer, k, size))
            expected.extend([event("admitted", peer, k, size), event("handler", peer, k, size)])
            if value.startswith("HOLD "):
                expected.append(event("handler-return-revoked", peer, k, size))
            elif value.startswith("CAST "):
                expected.append(event("output", peer, k, size))
                for target in (1, 2):
                    expected.append(f"broadcast-accepted transport={target} sequence={n} bytes={size+4}")
                    received(target, value)
            else:
                expected.extend([event("output", peer, k, size + 6), event("send-accepted", peer, k, size + 10)])
                received(peer, "REPLY " + value)

        for peer in new:
            name = "guest" if n else ("alice" if peer == 1 else "bob")
            sizes[peer] += len("JOIN " + name) + 4
            expected.extend([event("bound", peer), event("send-accepted", peer, 0, len("JOINED " + name) + 4)])
            received(peer, "JOINED " + name)
        if n:
            first = self.commands + 1
            command(a, f"HOLD {n}")
            command(1, f"PING a{n}")
            command(c, f"c{n}")
            command(2, f"PING b{n}")
            for old in (a, b):
                expected.extend([event("superseded", old), event("rebound", old + 1),
                                 event("deferred-offline", old), event("late-offline-ignored", old),
                                 event("survivor", c)])
            if idle:
                for i in range(1, 21):
                    for peer, letter in ((1, "a"), (2, "b")):
                        command(peer, f"PING {letter}{n}.{i}")
                expected.extend([event("expired", c), event("idle-close", c)])
            else:
                expected.append(event("peer-eof", c))
            command(d, f"d{n}")
            expected.extend([f"ol abort transport={d} native={reset}", event("reset", d)])
            command(1, f"a{n}")
            command(2, f"b{n}")
            command(1, f"CAST {n}")
            reclaimed = f"ol reclaimed={4*n} timers={2*n} deferred=0 guestIndexes=0 witnesses=0"
            expected.append(reclaimed)

        require(rows[-4:] == [self.owners[0], event("resident", 1), event("resident", 2),
                              f"online live=2 retired={4*n} commands={self.commands} broadcasts={n} "
                              f"cancelled={2*n} pending=0 bytes=0 timers=0"], "incorrect resident checkpoint")
        events, pulses, ages = [], [], []
        reads, actual = Counter(), defaultdict(list)
        start = self.elapsed
        for row in rows[:-4]:
            if match := re.fullmatch(r"read transport=(\d+) bytes=([1-9]\d*)", row):
                reads[int(match[1])] += int(match[2])
            elif match := re.fullmatch(r"peer received .+ peer=(\d+) sequence=\d+", row):
                actual[int(match[1])].append(row)
            elif match := re.fullmatch(r"ol pulse=(\d+) elapsed_ms=(\d+)", row):
                stamp = int(match[2])
                require(int(match[1]) == len(pulses) and (250 if pulses else 0) <= stamp-self.elapsed <= 5000,
                        "invalid heartbeat progress")
                self.elapsed = stamp
                pulses.append(row)
            elif match := re.fullmatch(rf"ol idle transport={c} age_ms=(\d+)", row):
                self.age = int(match[1])
                require(idle and self.age >= 5000, "premature guest expiry")
                ages.append(row)
            else:
                events.append(row)
        require(reads == sizes, "wire input mismatch")
        require(actual == receipts, "wrong receipt, target or sequence")
        require(Counter(events) == Counter(expected), "incorrect command, binding or settlement")
        check_command_order(events)
        require(len(ages) == int(idle) and len(pulses) == (21 if idle else int(bool(n))), "missing progress")
        if not n:
            return

        # Require causal edges, allowing genuine interleaving of two TCP
        # disconnects, owner send telemetry and client receipt records.
        def ordered(*chain: str) -> None:
            pos = -1
            for item in chain:
                try:
                    pos = rows.index(item, pos + 1)
                except ValueError as error:
                    raise TraceError(f"round {n}: invalid order at {item}") from error

        ordered(event("handler", a, first, len(f"HOLD {n}")),
                event("admitted", 1, first+1, len(f"PING a{n}")),
                event("bound", b), event("superseded", a), event("rebound", b), receipts[b][0],
                event("bound", c), event("superseded", b), event("rebound", c), receipts[c][0],
                event("handler-return-revoked", a, first, len(f"HOLD {n}")), receipts[1][0],
                event("late-offline-ignored", b), event("survivor", c),
                event("late-offline-ignored", a), event("survivor", c), receipts[c][1], receipts[2][0])
        for old in (a, b):
            ordered(event("superseded", old), event("deferred-offline", old), event("late-offline-ignored", b))
        for peer in (1, 2):
            for i, pulse in enumerate(pulses):
                ordered(receipts[peer][i], pulse, receipts[peer][i+1])
        if idle:
            require(self.elapsed - start >= self.age, "inconsistent guest age")
            ordered(receipts[c][1], event("expired", c), ages[0], event("idle-close", c))
        ordered(event("idle-close" if idle else "peer-eof", c), event("bound", d), receipts[d][1],
                event("reset", d), receipts[1][-2], receipts[2][-2], receipts[1][-1], receipts[2][-1])
        require(rows.index(receipts[2][-1]) < rows.index(reclaimed), "reclamation order")
        for peer in new:
            del self.network[peer], self.bindings[peer], self.sequences[peer]


def verify_churn_run(log: Iterable[str], diagnostics: Iterable[bytes], rounds: int, pid: int) -> dict:
    lines, errors = iter(log), iter(diagnostics)
    require(type(rounds) is int and rounds > 0 and type(pid) is int and pid > 0, "invalid run request")
    require(take(lines) == f"ol churn pid={pid} rounds={rounds}", "unexpected process")
    server = re.fullmatch(r"ol server starts=1 port=(\d+)", take(lines))
    require(server and 0 < int(server[1]) <= 65535, "missing single server")
    state = Ledger(section(lines), server[1])
    require(take(lines) == "ol ready", "missing ready")
    reset = 0
    for n in range(1, rounds + 1):
        require(take(lines) == f"ol round={n}", "missing or restarted round")
        diag = next(errors, b"")
        match = re.search(rb"TcpConnection error on gateway#(\d+): (10054|104) ", diag)
        require(match and len(diag) <= 1024 and int(match[1]) == 4*n+2 and
                (not reset or int(match[2]) == reset), "wrong reset diagnostic")
        reset = int(match[2])
        state.reconcile(section(lines), n, reset)
        end = re.fullmatch(rf"ol retired={4*n} rebounds={2*n} elapsed_ms=(\d+)", take(lines))
        require(end and 0 <= int(end[1])-state.elapsed <= 5000, "incomplete round or stalled residents")
        state.elapsed = int(end[1])
    peers, total = 4 * rounds + 2, state.commands
    for row in (
        "stop admitted live=2 outstanding=0 revokedReply=0",
        f"logic accepted={total} handled={total} rejectedStale=0 droppedStale={rounds}",
        "budget final owners=2 tasks=0 bytes=0",
        f"owners=4 peers={peers} bound={peers} commands={total} unicasts={peers+total-2*rounds} "
        f"broadcasts={rounds} cancelled={2*rounds} stale=0 Drained remaining=0",
        "drain observers=3 initial=2 forced=0 backlog=0 workerExits=2",
        f"ol finished pid={pid} rounds={rounds}",
    ):
        require(take(lines) == row, "incorrect final drain")
    require(next(lines, None) is None and next(errors, None) is None, "extra terminal or diagnostic")
    idle = (rounds + 24) // 25
    return dict(mode="OL2" if rounds >= 250 else "churn-smoke", rounds=rounds, pid=pid,
                elapsed_ms=state.elapsed, lifecycles=4*rounds, replacements=2*rounds, late=2*rounds,
                idle=idle, eof=rounds-idle, resets=rounds, native_reset=reset, stale_outputs=rounds,
                commands=total, heartbeats=2*rounds+40*idle, broadcasts=rounds)


def verify_evidence(directory: Path, *, smoke: bool = False) -> dict:
    result = verified_identity(directory)
    require(result["mode"] == ("churn-smoke" if smoke else "OL2"), "wrong churn profile")
    path, err = directory / "churn.log", directory / "diagnostics.log"
    require(result["log_sha256"] == file_digest(path) and result["diagnostics_sha256"] == file_digest(err),
            "churn digest mismatch")
    with path.open(encoding="utf-8") as log, err.open("rb") as diagnostics:
        observed = verify_churn_run(log, diagnostics, result["rounds"], result["pid"])
    require(all(result[k] == v for k, v in observed.items()), "incorrect churn totals")
    require(observed["elapsed_ms"] <= result["process_seconds"] * 1000 + 1, "invalid churn lifetime")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--evidence-dir", type=Path, required=True)
    parser.add_argument("--smoke", action="store_true")
    args = parser.parse_args()
    report = verify_evidence(args.evidence_dir, smoke=args.smoke)
    print(f"verified {report['mode']}: {report['lifecycles']} lifecycles, {report['replacements']} replacements")
