# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Causal replay of the persistent clients and the five bounded CR6 stage traces."""

from __future__ import annotations

from collections import Counter
import hashlib
import re

import verify_gateway_burst as burst
import verify_gateway_recovery as recovery
import verify_gateway_restart as restart
import verify_gateway_sessions as sessions
from verify_gateway_client import PATH, PLAYERS, UP, verify_client
from verify_gateway_online import READ
from verify_gateway_traces import TraceError, require

CASES = (verify_client, recovery.verify_recovery, sessions.verify_sessions, burst.verify_burst, restart.verify_restart)
DIAGNOSTICS = (None, recovery.verify_diagnostics, sessions.verify_diagnostics,
               burst.verify_diagnostics, restart.verify_diagnostics)


def until(rows, prefix, limit):
    block = []
    for _ in range(limit):
        row = next(rows, None)
        require(row is not None, f"truncated before {prefix}")
        if row.startswith(prefix):
            return block, row
        block.append(row)
    raise TraceError(f"oversize block before {prefix}")


def expect(rows, expected):
    require(next(rows, None) == expected, f"expected {expected}")


def case(rows, errors, pid, window, stage, seen, profile, residents):
    tag = f"window={window} stage={stage}"
    expect(rows, "cr6 case " + tag)
    lines, done = until(rows, "cr6 done ", profile["max_rows"]+1)
    match = re.fullmatch(fr"cr6 done {tag} elapsed_us=([1-9]\d*)", done)
    require(match and int(match[1]) <= 30_000_000, "case deadline or identity")
    duration = int(match[1])
    text = "\n".join(lines)
    digest = hashlib.sha256(text.encode()).digest()
    require(digest not in seen, "reused a prior window's scenario")
    seen.add(digest)
    CASES[stage-1](text, pid)
    owners = set(re.findall(r" (?:thread|c|m|l|n)=(\d+)\b", text))
    require(not owners.intersection(residents.owners), "temporary owner aliases a permanent thread")
    require(residents.paths["alice"][9] not in re.findall(r" server=(\d+)\b", text),
            "temporary server aliases the permanent listener")
    native = f"pid={pid} {tag}".encode()
    expect(errors, b"cr6 native " + native)
    diagnostics, end = until(errors, b"cr6 end-native ", 10)
    require(end == b"cr6 end-native " + native, "misattributed diagnostics")
    check = DIAGNOSTICS[stage-1]
    if check:
        check(text, diagnostics)
    else:
        require(not diagnostics, "unexpected CR1 error")
    if stage == 2:
        require(duration >= 3_500_000, "missing listener or retry interval")
    if stage == 5:
        elapsed = int(re.search(r"cr5 backoff delay_ms=500 elapsed_ms=(\d+)", text)[1])
        require(duration >= (550+elapsed)*1000, "missing restart interval")
    return duration, Counter(" ".join(r.split()[:2]) for r in lines)


def ledger(counts: Counter) -> dict:
    def total(action):
        return sum(counts[f"cr{i} {action}"] for i in range(1, 6))

    # JOIN and broadcasts make frame counts different from accepted game
    # commands. Late decoded events are not additional request terminals.
    require(total("up") == total("closed") == total("accepted") == 47, "unbalanced transports")
    require(total("sent") == 130 and total("received") == 117, "wrong wire totals")
    require(sum(v for k, v in counts.items() if k.startswith("admitted ")) == 78, "wrong admissions")
    require(counts["cr2 lost"] == 4 and counts["cr3 settled"] == 3 and counts["cr3 revoked"] == 8 and
            counts["cr4 rejected"] == 4 and counts["cr5 lost"] == 1 and counts["cr5 cancelled"] == 2,
            "wrong recovery terminals")
    return dict(peers=47, commands=78, sent=130, received=117, lost=5, revoked=8, matched=3, rejected=4,
                cancelled=2, restarts=1)


def order(*indices):
    require(all(a < b for a, b in zip(indices, indices[1:])), f"resident order {indices}")


class Residents:
    def __init__(self, rows):
        login, online = until(rows, "online ", 100)
        self.paths = {}
        self.activity = 0
        for key, name in enumerate(PLAYERS, 1):
            path = next(rows, "")
            match = PATH.fullmatch(path.replace("cr6 path ", "cr1 path ", 1))
            require(path.startswith("cr6 path ") and match and match[1] == name and
                    match.group(6, 7, 8) == (str(key),)*3, "wrong permanent binding")
            self.paths[name] = match
        a, b = self.paths.values()
        self.owners = {a[2], a[3], a[4], a[5], b[5]}
        require(a.group(2, 3, 4, 9) == b.group(2, 3, 4, 9) and 0 < int(a[9]) <= 65535 and
                len(self.owners) == 5, "wrong permanent owners")
        self.batch(login, online, 0)

    def record(self, actor, action, request=0, size=0):
        p = self.paths[actor]
        owner = p[4] if action == "handler" else p[5] if action == "send-accepted" else p[3]
        return (f"{action} thread={owner} session={p[6]} transport={p[7]} generation={p[8]} "
                f"request={request} bytes={size}")

    def batch(self, lines, online, seq):
        require(online == f"online live=2 retired=0 commands={seq*2} broadcasts=0 cancelled=0 pending=0 bytes=0 timers=0",
                "incomplete resident settlement")
        expected = []
        events = [r for r in lines if not READ.fullmatch(r)]
        require(len(events) == len(set(events)), "duplicate resident event")
        commands = [r for r in events if r.startswith("cr6 command ")]
        require(len(commands) == (2 if seq else 0), "resident command count")
        ports = {self.paths["alice"][9]}
        positions = {r: i for i, r in enumerate(lines)}
        stages = []
        sent_at, receipts = [], []
        times = []

        def take(row):
            require(row in positions, f"missing resident event {row}")
            expected.append(row)
            return positions[row]

        def record(action, request=0, size=0):
            return take(self.record(name, action, request, size))

        for key, name in enumerate(PLAYERS, 1):
            path = self.paths[name]
            body = f"PING {name}/1/{seq}" if seq else "JOIN " + name
            reply = "REPLY " + body if seq else "JOINED " + name
            tag = f"player={name} epoch=1 frame={seq+1}"
            sent = take(f"cr6 sent {tag} bytes={len(body)+4} payload={body}")
            sent_at.append(sent)
            received = take(f"cr6 received {tag} bytes={len(reply)+4} payload={reply}")
            receipts.append(received)
            reads = [(i, int(r[2])) for i, row in enumerate(lines) if (r := READ.fullmatch(row)) and r[1] == str(key)]
            require(sum(n for _, n in reads) == len(body)+4, "resident TCP byte count")
            resident = record("resident")
            order(sent, received, resident)
            if not seq:
                up = next((r for r in events if r.startswith(f"cr6 up player={name} ")), "")
                match = UP.fullmatch(up.replace("cr6 up ", "cr1 up ", 1))
                require(match and int(match[2]) <= 65535 and match[2] not in ports and
                        match[3] == path[9] and match[4] == path[2], "resident socket pair")
                ports.add(match[2])
                accept = take(f"cr6 accepted transport={key} port={match[2]} thread={path[5]}")
                started = take(up)
                if name == "bob":
                    order(first_receipt, min(started, accept))
                first_receipt = received
                order(started, sent)
                order(max(started, accept), reads[0][0])
                result = record("bound")
                order(reads[-1][0], result)
                request = 0
            else:
                if name == "bob":
                    order(sent_at[0], reads[0][0])
                source = next((r for r in commands if r.startswith(f"cr6 command player={name} ")), "")
                request = 2*seq-1 + (commands[0] != source)
                match = re.fullmatch(fr"cr6 command player={name} transport={key} request={request} "
                                     fr"activity=(\d+) payload={body}", source)
                require(match, "wrong resident request identity")
                incoming = take(source)
                admitted = record("admitted", request, len(body))
                handled = record("handler", request, len(body))
                result = record("output", request, len(reply))
                order(reads[-1][0], incoming, min(admitted, handled))
                order(max(admitted, handled), result)
                stages.append((incoming, admitted, handled, result, int(match[1])))
            write = record("send-accepted", request, len(reply)+4)
            order(result, write, resident)
            order(result, received)

        order(*sent_at)
        if seq:
            order(sent_at[1], min(receipts))
            first, second = sorted(stages)
            order(first[1], second[0])
            require(not second[0] < first[3] < second[1], "M output inside admission")
            order(first[2], second[2])
            order(first[3], second[3])
            times = [first[4], second[4]]
            require(self.activity < times[0] <= times[1], "stale heartbeat activity")
            self.activity = times[1]
        require(Counter(events) == Counter(expected) and
                lines[-2:] == [self.record(name, "resident") for name in PLAYERS], "unexpected resident work")
        return times

    def finish(self, rows, pulses):
        terminal, online = until(rows, "online ", 12)
        release = "cr6 released nodes=0 weak=0 timers=0 exceptions=0"
        expected = [release]
        for player in PLAYERS:
            expected.extend([f"cr6 {stage} player={player} epoch=1" for stage in ("closing", "down")])
            expected.extend([f"cr6 closed player={player} epoch=1 reason=GracefulShutdown",
                             self.record(player, "peer-eof")])
        require(Counter(terminal) == Counter(expected), "bad permanent close")
        closes = []
        for pos in (1, 5):
            start, down, close, eof = (terminal.index(e) for e in expected[pos:pos+4])
            order(start, down, close, terminal.index(release))
            order(start, eof)
            closes.append((down, close))
        order(terminal.index(expected[1]), terminal.index(expected[5]), min(closes)[0])
        order(min(closes)[1], max(closes)[0])
        n = 2*pulses
        require(online == f"online live=0 retired=2 commands={n} broadcasts=0 cancelled=0 pending=0 bytes=0 timers=0",
                "missing final quiet checkpoint")
        for line in ("stop admitted live=0 outstanding=0 revokedReply=0",
                     f"logic accepted={n} handled={n} rejectedStale=0 droppedStale=0",
                     "budget final owners=0 tasks=0 bytes=0",
                     f"owners=4 peers=2 bound=2 commands={n} unicasts={n+2} broadcasts=0 cancelled=0 stale=0 Drained remaining=0",
                     "drain observers=3 initial=0 forced=0 backlog=0 workerExits=2"):
            expect(rows, line)
