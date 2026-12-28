# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Reconcile one OL3 installed gateway process, retaining only one phase."""

from __future__ import annotations

import argparse
from collections import Counter, defaultdict
from collections.abc import Iterable
from pathlib import Path
import re

from verify_gateway_churn import BOUND, CONNECTED, Ledger, section
from verify_gateway_online import check_command_order, file_digest, take, verified_identity
from verify_gateway_traces import TraceError, require

PHASES = ("slow", "count", "bytes", "cast", "expiry")
HIGH = 65536
CONNECTION = 4198404
LOOP = CONNECTION + 4096


def ordered(rows: list[str], *chain: str) -> None:
    position = -1
    for event in chain:
        try:
            position = rows.index(event, position + 1)
        except ValueError as error:
            raise TraceError(f"incorrect pressure order at {event}") from error


def fields(row: str, pattern: str) -> tuple[int, ...]:
    match = re.fullmatch(pattern, row)
    require(match is not None, f"invalid pressure record: {row}")
    return tuple(map(int, match.groups()))


def check_budgets(rows: list[str], paused: bool) -> None:
    require(len(rows) == 3, "missing TCP scopes")
    loops = []
    for row in rows[:2]:
        pending, peak, limit = fields(row, r"tcp loop pending=(\d+) peak=(\d+) limit=(\d+)")
        require(limit == LOOP and pending <= peak <= limit and peak > 0, "loop budget")
        loops.append(pending)
    count, server, shared, peak_s, peak_g = fields(
        rows[2], r"tcp scopes pressuredLoops=(\d+) server=(\d+) global=(\d+) peaks=(\d+)/(\d+)")
    require(sum(x >= HIGH for x in loops) == count == int(paused), "wrong pressured loop count")
    require(server <= peak_s <= 2*LOOP and shared <= peak_g <= 4*LOOP and min(peak_s, peak_g) >= HIGH,
            "server or global budget")
    require(min(server, shared) >= HIGH if paused else not any([server, shared, *loops]), "TCP recovery")


def closed(row: str) -> int:
    peer, peak = fields(row, rf"tcp closed transport=(\d+) pending=0 peak=(\d+) limit={CONNECTION}")
    require(0 < peak <= CONNECTION, "closed TCP budget")
    return peer


class Pressure:
    def __init__(self, initial: list[str], port: str):
        # Identical OL2 resident setup, including both independent TCP receipts.
        self.live = Ledger(initial, port)
        self.retired = self.rejects = self.casts = self.longest = self.seed_owner = 0

    def stamp(self, now: int, minimum: int = 0) -> None:
        gap = now - self.live.elapsed
        require(minimum <= gap <= 5000, "stalled resident or premature sample")
        self.longest = max(gap, self.longest)
        self.live.elapsed = now

    def event(self, stage: str, peer: int, request: int = 0, size: int = 0) -> str:
        thread = self.live.owners[2 if stage == "handler" else 1]
        if stage == "send-accepted":
            thread = self.live.network[peer]
        sid, gen = self.live.bindings[peer]
        return (f"{stage} thread={thread} session={sid} transport={peer} "
                f"generation={gen} request={request} bytes={size}")

    def receive(self, peer: int, payload: str) -> str:
        self.live.sequences[peer] += 1
        row = f"peer received {payload} peer={peer} sequence={self.live.sequences[peer]}"
        self.receipts[peer].append(row)
        return row

    def join(self, peer: int, name: str) -> None:
        self.sizes[peer] += len(name) + 9
        self.expected.extend([self.event("bound", peer), self.event("send-accepted", peer, 0, len(name) + 11)])
        self.receive(peer, "JOINED " + name)

    def command(self, peer: int, payload: str, reject: bool = False) -> str:
        request = self.live.commands + self.rejects + 1
        length = len(payload)
        self.sizes[peer] += length + 4
        if reject:
            self.rejects += 1
            row = self.event("QueueFull-close", peer, request, length)
            self.expected.append(row)
            return row
        self.live.commands += 1
        if payload.startswith("PING "):
            self.expected.append(self.event("heartbeat", peer, request, length))
        self.expected.extend([self.event("admitted", peer, request, length),
                              self.event("handler", peer, request, length)])
        if payload.startswith("CAST "):
            self.casts += 1
            self.expected.append(self.event("output", peer, request, length))
            for target in (1, 2):
                text = "reserve-hold" if target == 1 and peer == 2 else payload
                self.expected.append(f"broadcast-accepted transport={target} sequence={self.casts} bytes={len(text)+4}")
                self.receive(target, text)
            return self.receipts[2][-1]
        size = 4194304 if payload == "bulk" else length + 6
        self.expected.extend([self.event("output", peer, request, size),
                              self.event("send-accepted", peer, request, size + 4)])
        return self.receive(peer, "frame bytes=4194308" if payload == "bulk" else "REPLY " + payload)

    def slow(self, guest: int, n: str) -> None:
        self.join(guest, "slow")
        bulk = self.command(guest, "bulk")
        a = self.command(1, f"PING slowA{n}")
        b = self.command(2, f"PING slowB{n}")
        resume = self.command(guest, "resume")
        self.expected.append(self.event("peer-eof", guest))
        worker = self.live.network[guest]
        same = 1 if worker == self.live.network[1] else 2
        probe = f"ol3 slow={guest} owner={worker} same={same} other={3-same}"
        samples = [row for row in self.rows if row.startswith(("tcp loop ", "tcp scopes ", "slow transport=",
                                                               "high-water ", "ol3 slow="))]
        require(len(samples) == 16, "missing pressure snapshots")
        buffered, pending = fields(samples[0], r"high-water buffered=(\d+) threshold=65536 pending=(\d+) paused=1")
        require(HIGH <= buffered <= CONNECTION and HIGH <= pending <= CONNECTION, "high water bounds")
        for i, paused in enumerate((True, True, False)):
            offset = 1 + 5*i
            check_budgets(samples[offset:offset+3], paused)
            require(samples[offset+3] == probe, "incorrect slow owner mapping")
            pending, peak = fields(samples[offset+4],
                                   rf"slow transport={guest} paused={int(paused)} pending=(\d+) peak=(\d+)")
            require(HIGH <= peak <= CONNECTION and pending <= peak and
                    (pending >= HIGH if paused else pending == 0), "slow socket recovery")
        self.expected.extend(samples)
        ordered(self.rows, *samples[:6], a, b, *samples[6:11], bulk, *samples[11:], resume)

    def burst(self, guest: int, key: str, count: bool) -> None:
        resident, depth, size = (1, 4, 8) if count else (2, 2, 32)
        self.join(guest, "producer")
        self.join(guest+1, "excess")
        reply = self.command(resident, "PING " + key)
        burst = [self.command(guest, chr(65+i)*size) for i in range(depth)]
        denial = self.command(guest+1, "deny", reject=True)
        close = self.event("overload-close", guest+1)
        full = f"ol3 full={'count' if count else 'bytes'} depth={depth} bytes={depth*size} rejected={self.rejects}"
        resume = self.command(guest, "resume")
        self.join(guest+2, "excess")
        retry = self.command(guest+2, "deny")
        self.expected.extend([close, full, full, self.event("peer-eof", guest), self.event("peer-eof", guest+2)])
        ordered(self.rows, denial, close, full, reply, full, *burst, resume, retry)

    def partial(self, n: str) -> None:
        seeds = [row for row in self.rows if row.startswith("ol3 seed=")]
        require(len(seeds) == 1, "missing broadcast seed")
        owner, = fields(seeds[0], r"ol3 seed=1 owner=(\d+) tasks=1 bytes=16 limit=24")
        require(owner > 0 and self.seed_owner in (0, owner), "changed broadcast owner")
        self.seed_owner = owner
        text = f"CAST p{n}"
        require(16 + len(text) + 4 > 24, "insufficient broadcast load")
        drop = self.event("OwnerOutstandingByteLimit", 1, int(n), len(text)+4)
        partial = self.command(2, text)
        healthy = self.command(2, f"PING cast{n}")
        held = f"ol3 rollback={int(n)} held=1 tasks=1 bytes=16 rejected=1 sent=1"
        free = f"ol3 rollback={int(n)} held=0 tasks=0 bytes=0 rejected=1 sent=1"
        self.expected.extend([seeds[0], drop, held, held, free])
        ordered(self.rows, seeds[0], partial, held, healthy, held, self.receipts[1][0], free)
        ordered(self.rows, seeds[0], drop, held)

    def expiry(self, guest: int, n: str) -> None:
        start = self.live.elapsed
        cohort = "ol3 cohort=8 batch=2 timeout_ms=5000"
        self.expected.append(cohort)
        for i in range(8):
            self.join(guest+i, f"idle{i}")
            # A peer may observe bytes before N publishes completion of
            # send(). Both independent observations must precede the cohort.
            ordered(self.rows, self.event("send-accepted", guest+i, 0, 16), cohort)
            ordered(self.rows, self.receipts[guest+i][0], cohort)
            self.expected.extend([self.event("expired", guest+i), self.event("idle-close", guest+i)])
        pulses = [row for row in self.rows if row.startswith("ol3 pulse=")]
        require(len(pulses) == 24, "missing resident pulse")
        self.expected.extend(pulses)
        previous = cohort
        for i, pulse in enumerate(pulses, 1):
            stamp, = fields(pulse, rf"ol3 pulse={i} elapsed_ms=(\d+)")
            self.stamp(stamp, 250 if i <= 20 else 0)
            a = self.command(1, f"PING eA{n}.{i}")
            b = self.command(2, f"PING eB{n}.{i}")
            if i > 20:
                batch = f"ol3 expired=2 remaining={2*(24-i)} ready={int(i < 24)}"
                self.expected.append(batch)
                ordered(self.rows, previous, batch, a, b, pulse)
                chunk = self.rows[self.rows.index(previous)+1:self.rows.index(batch)]
                ages = [row for row in chunk if row.startswith("ol3 idle=")]
                require(len(ages) == 2, "incorrect expiry batch")
                for row in ages:
                    peer, age = fields(row, r"ol3 idle=(\d+) age_ms=(\d+)")
                    require(guest <= peer < guest+8 and 5000 <= age <= stamp-start, "premature expiry")
                    ordered(chunk, self.event("expired", peer), row)
                    ordered(self.rows, row, self.event("idle-close", peer))
                    self.expected.append(row)
            else:
                ordered(self.rows, previous, a, b, pulse)
            previous = pulse
        self.join(guest+8, "idle0")
        fresh = self.command(guest+8, "fresh")
        self.expected.append(self.event("peer-eof", guest+8))
        ordered(self.rows, pulses[-1], self.receipts[guest+8][0], fresh)

    def phase(self, rows: list[str], kind: str, n: str) -> None:
        key = kind + str(n)
        self.rows, self.expected = rows, []
        self.sizes, self.receipts = Counter(), defaultdict(list)
        first = self.retired + 3
        guests = range(first, first + dict(slow=1, count=3, bytes=3, cast=0, expiry=9)[kind])
        connected, bound, closures = [], [], []
        actual, reads, wire = [], Counter(), defaultdict(list)
        for row in rows[:-4]:
            if match := re.fullmatch(r"read transport=(\d+) bytes=([1-9]\d*)", row):
                reads[int(match[1])] += int(match[2])
                continue
            if match := re.fullmatch(r"peer received .+ peer=(\d+) sequence=\d+", row):
                wire[int(match[1])].append(row)
                continue
            if match := CONNECTED.fullmatch(row):
                peer = int(match[1])
                require(peer in guests and match[2] in self.live.owners.groups()[2:4], "foreign worker")
                connected.append(peer)
                self.live.network[peer] = match[2]
                continue
            if match := BOUND.fullmatch(row):
                sid, peer, gen = map(int, match.groups()[1:])
                require(connected and connected[-1] == peer and sid > self.live.last_session and
                        gen > self.live.last_generation, "wrong temporary binding")
                self.live.last_session, self.live.last_generation = sid, gen
                self.live.bindings[peer] = (sid, gen)
                bound.append(peer)
            if row.startswith("tcp closed "):
                closures.append(closed(row))
                continue
            actual.append(row)
        require(connected == bound == sorted(closures) == list(guests), "incomplete temporary lifecycle")
        if kind == "slow":
            self.slow(first, n)
        elif kind in ("count", "bytes"):
            self.burst(first, key, kind == "count")
        elif kind == "cast":
            self.partial(n)
        else:
            self.expiry(first, n)
        a = self.command(1, "a" + key)
        b = self.command(2, "b" + key)
        self.command(1, "CAST " + key)
        ordered(rows, a, b, self.receipts[1][-1], self.receipts[2][-1])
        self.retired += len(guests)
        if guests:
            reclaimed = f"ol3 reclaimed={self.retired} witnesses=0 guestIndexes=0"
            self.expected.append(reclaimed)
        require(rows[-4:] == [self.live.owners[0], self.event("resident", 1), self.event("resident", 2),
                              f"online live=2 retired={self.retired} commands={self.live.commands} "
                              f"broadcasts={self.casts} cancelled=0 pending=0 bytes=0 timers=0"],
                "incorrect pressure checkpoint")
        require(reads == self.sizes, "incorrect input bytes")
        require(wire == self.receipts, "wrong pressure receipt, target or sequence")
        require(Counter(actual) == Counter(self.expected), f"{key}: incorrect command, limit or settlement")
        check_command_order(actual)
        if guests:
            # Different owners can retire guests independently, but all close
            # records and both recovery receipts precede the quiet checkpoint.
            boundary = rows.index(reclaimed)
            terminal = ("tcp closed ", "peer-eof ", "idle-close ", "overload-close ")
            require(rows.index(self.receipts[2][-1]) < boundary and
                    not any(row.startswith(terminal) for row in rows[boundary+1:]), "reclamation order")
        for peer in guests:
            del self.live.network[peer], self.live.bindings[peer], self.live.sequences[peer]


def verify_pressure_run(log: Iterable[str], rounds: int, pid: int, *, uniform: bool = False) -> dict:
    lines = iter(log)
    require(type(rounds) is int and rounds > 0 and type(pid) is int and pid > 0, "invalid run request")
    require(take(lines) == f"ol3 start pid={pid} rounds={rounds}", "incorrect pressure process")
    server = re.fullmatch(r"ol server starts=1 port=(\d+)", take(lines))
    require(server and 0 < int(server[1]) <= 65535, "incorrect server start")
    state = Pressure(section(lines), server[1])
    require(take(lines) == "ol ready", "missing readiness")
    for n in range(1, rounds+1):
        tag = f"{n:08d}" if uniform else str(n)
        for kind in PHASES:
            key = kind + tag
            require(take(lines) == "ol3 phase=" + key, "restarted or missing phase")
            state.phase(section(lines), kind, tag)
            stamp, = fields(take(lines), rf"ol3 settled={key} elapsed_ms=(\d+)")
            state.stamp(stamp)
    peers, commands, casts = state.retired + 2, state.live.commands, state.casts
    require((peers, commands, casts, state.rejects) == (16*rounds+2, 82*rounds, 6*rounds, 2*rounds),
            "incorrect aggregate pressure load")
    require(take(lines) == "stop admitted live=2 outstanding=0 revokedReply=0", "invalid stop")
    require(take(lines) == f"logic accepted={commands} handled={commands} rejectedStale=0 droppedStale=0",
            "incorrect final queue")
    require(sorted(closed(take(lines)) for _ in range(2)) == [1, 2], "incorrect resident release")
    require(take(lines) == "budget final owners=2 tasks=0 bytes=0", "incorrect final reservation")
    check_budgets([take(lines) for _ in range(3)], False)
    for row in (
        f"owners=4 peers={peers} bound={peers} commands={commands} unicasts={peers+commands-casts} "
        f"broadcasts={casts} cancelled=0 stale=0 Drained remaining=0",
        "drain observers=3 initial=2 forced=0 backlog=0 workerExits=2",
        f"ol3 finished pid={pid} rounds={rounds}",
    ):
        require(take(lines) == row, "incorrect pressure drain")
    require(next(lines, None) is None, "extra pressure terminal")
    return dict(mode="OL3" if rounds >= 2 else "pressure-smoke", pid=pid, rounds=rounds, phases=5*rounds,
                elapsed_ms=state.live.elapsed, longest_gap_ms=state.longest, temporary=state.retired,
                same_worker=rounds, other_worker=rounds, queue_rejects=state.rejects, partial_rejects=rounds,
                expired=8*rounds, commands=commands, broadcasts=casts)


def verify_evidence(directory: Path, *, smoke: bool = False) -> dict:
    result = verified_identity(directory)
    require(result["mode"] == ("pressure-smoke" if smoke else "OL3"), "wrong pressure profile")
    path = directory / "pressure.log"
    require(result["log_sha256"] == file_digest(path), "pressure digest mismatch")
    with path.open(encoding="utf-8") as log:
        observed = verify_pressure_run(log, result["rounds"], result["pid"])
    require(all(result[k] == v for k, v in observed.items()), "incorrect pressure totals")
    require(observed["elapsed_ms"] <= result["process_seconds"] * 1000 + 1, "invalid pressure lifetime")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--evidence-dir", type=Path, required=True)
    parser.add_argument("--smoke", action="store_true")
    args = parser.parse_args()
    report = verify_evidence(args.evidence_dir, smoke=args.smoke)
    print(f"verified {report['mode']}: {report['rounds']} rounds, {report['phases']} recoveries")
