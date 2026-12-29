# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Replay both CR4 cycles, correlating concurrent accepts by their actual TCP endpoints."""

from __future__ import annotations

from collections import Counter
from dataclasses import dataclass
from pathlib import Path
import re

from verify_gateway_client import verify_evidence
from verify_gateway_online import file_digest
from verify_gateway_traces import require


RESIDENTS = ("alice", "bob")
GROUP = ("p0", "p1", "p2", "p3", "excess", "swapA")
HIGH, CONNECTION, LOOP, SERVER, GLOBAL = 65536, 4198404, 4202500, 8405000, 16810000


def order(*positions: int) -> None:
    require(all(a < b for a, b in zip(positions, positions[1:])), f"invalid CR4 order {positions}")


@dataclass
class Link:
    actor: str
    epoch: int
    port: int
    transport: int
    owner: str
    session: int
    generation: int
    frame: int = 0
    closing_input: int = 0
    closing_send: int = 0

    @property
    def player(self) -> str:
        return "swap" if self.actor.startswith("swap") else self.actor

    @property
    def client(self) -> str:
        return f"player={self.actor} epoch={self.epoch}"

    @property
    def binding(self) -> str:
        return f"session={self.session} transport={self.transport} generation={self.generation}"


class Replay:
    def __init__(self, rows: list[str]):
        self.rows = rows
        self.unused = {}
        self.live = {}
        self.epochs = Counter()
        self.wave = 0
        self.relay = 0
        self.transports = set()
        self.created = set()
        starts = [i for i, r in enumerate(rows) if r.startswith("cr4 step=")]
        phases = ["residents", "seed"] + [f"{w}.{s}" for w in (1, 2)
                  for s in ("slow", "batch", "count", "bytes", "reuse", "retire", "quiet")] + ["stop"]
        require(starts and starts[0] == 1 and [rows[i] for i in starts] == ["cr4 step=" + s for s in phases],
                "missing or duplicate phase")
        self.steps = iter(zip(starts, starts[1:]+[len(rows)-1]))
        paths = [m for row in rows if (m := re.fullmatch(
            r"cr4 path player=alice c=(\d+) m=(\d+) l=(\d+) n=(\d+) session=1 transport=1 generation=1 server=(\d+)", row))]
        require(len(paths) == 4, "lost original resident")
        self.c, self.m, self.l, self.n1, self.server = paths[0].groups()
        require(0 < int(self.server) <= 65535, "listener port")
        # Each worker allocates its transport before printing. Different
        # workers may publish in either order. M always completes one submit
        # before starting the next, even if L has already begun handling it.
        last = Counter()
        submitting = None
        for r in rows:
            if a := re.fullmatch(r"cr4 accepted transport=(\d+) port=\d+ thread=(\d+)", r):
                require(int(a[1]) > last[a[2]], "reversed local worker publication")
                last[a[2]] = int(a[1])
            if cmd := re.match(r"cr4 command .* request=(\d+) ", r):
                require(not submitting, "overlapping M admission")
                submitting = cmd[1]
            if result := re.match(r"(?:admitted|QueueFull-close) .* request=(\d+) ", r):
                require(result[1] == submitting, "wrong admission result")
                submitting = None
        require(not submitting, "missing admission result")
        # Generation follows M authentication, not the independent N allocation order.
        for stage, field, expected in (("bound", "generation", range(1, 31)), ("cr4 command", "request", range(1, 47)),
                                       ("admitted", "request", None), ("handler", "request", None),
                                       ("output", "request", None)):
            ids = [int(m[1]) for r in rows if r.startswith(stage + " ") and
                   (m := re.search(rf" {field}=(\d+) ", r))]
            require(ids == (list(expected) if expected else sorted(set(ids))), f"bad {stage} order")

    def step(self) -> None:
        require(not self.unused, f"CR4 unexpected records {list(self.unused.items())[:3]}")
        start, end = next(self.steps)
        self.unused = {i: self.rows[i] for i in range(start+1, end)}

    def take(self, value: str) -> int:
        i = next((i for i, r in self.unused.items() if r == value), None)
        require(i is not None, f"CR4 missing {value}")
        del self.unused[i]
        return i

    def match(self, pattern: str) -> tuple[int, re.Match]:
        regex = re.compile(pattern)
        found = next(((i, m) for i, r in self.unused.items() if (m := regex.fullmatch(r))), None)
        require(found is not None, f"CR4 missing {pattern}")
        del self.unused[found[0]]
        return found

    def event(self, link: Link, stage: str, request: int = 0, size: int = 0) -> int:
        owner = link.owner if stage == "send-accepted" else self.l if stage == "handler" else self.m
        return self.take(f"{stage} thread={owner} {link.binding} request={request} bytes={size}")

    def frame(self, link: Link, body: str, size: int, direction: str) -> int:
        return self.take(f"cr4 {direction} {link.client} frame={link.frame} bytes={size} payload={body}")

    def read(self, link: Link, body: str) -> tuple[int, int, int]:
        link.frame += 1
        size = len(body)+4
        sent = self.frame(link, body, size, "sent")
        chunks = []
        while size > 0:
            pos, chunk = self.match(rf"read transport={link.transport} bytes=([1-9]\d*)")
            chunks.append(pos)
            size -= int(chunk[1])
        require(size == 0, "input byte count")
        # The relay cannot forward a later request before the corresponding S task returns.
        if link.actor == "slow" and link.frame > 1:
            order(sent, chunks[0])
        return sent, chunks[0], chunks[-1]

    def response(self, link: Link, req: int, body: str, sent: int, source: int) -> tuple[int, int]:
        size = 4194308 if body == "bulk" else len(body)+4
        ack = self.event(link, "send-accepted", req, size)
        receipt = self.frame(link, body, size, "received")
        order(source, ack)
        order(source, receipt)
        order(sent, receipt)
        if link.actor == "slow":
            forwarded = self.take(f"cr4 forwarded epoch={self.wave} frame={link.frame} bytes={size}")
            order(source, forwarded, receipt)
        return receipt, ack

    def login(self, actor: str, prior: Link | None = None, submitted: int = 0) -> tuple[int, int, int]:
        self.epochs[actor] += 1
        epoch = self.epochs[actor]
        who = f"player={actor} epoch={epoch}"
        begin = self.take(f"cr4 connect {who} retry=0")
        up, u = self.match(rf"cr4 up {who} port=([1-9]\d*) server=(\d+) thread=(\d+)")
        port = int(u[1])
        if actor == "slow":
            relay, hop = self.match(rf"cr4 relay epoch={epoch} port=(\d+) downstream={port} upstream=(\d+) window=16384")
            require(u[2] == hop[1] and u[3] not in self.owners and self.relay in (0, int(hop[1])), "wrong relay")
            # These are sockets with different destinations. Their outgoing
            # source ports can legitimately coincide.
            self.relay = int(hop[1])
            require(0 < self.relay <= 65535 and self.relay != int(self.server) and
                    0 < port <= 65535 and port != self.relay, "aliased relay")
            port = int(hop[2])
            require(not hasattr(self, "slow_owner") or self.slow_owner == u[3], "S changed")
            self.slow_owner = u[3]
        else:
            require((u[2], u[3]) == (self.server, self.c), "wrong client loop or server")
        require(0 < port <= 65535 and port not in {int(self.server), self.relay} and
                all(x.port != port for x in self.live.values()), "simultaneous socket alias")
        accepted, a = self.match(rf"cr4 accepted transport=(\d+) port={port} thread=(\d+)")
        t = int(a[1])
        require(1 <= t <= 30 and t not in self.transports, "duplicate transport")
        self.transports.add(t)
        if actor in RESIDENTS:
            require(t == RESIDENTS.index(actor)+1, "resident moved")
        else:
            require(a[2] in self.workers, "unrecognized N")
        bound, b = self.match(rf"bound thread={self.m} session=([1-9]\d*) transport={t} generation=(\d+) request=0 bytes=0")
        link = Link(actor, epoch, port, t, a[2], int(b[1]), int(b[2]))
        require(actor not in self.live and len(self.live) < 9, "overlapping client or admission overflow")
        self.live[actor] = link
        sent, first, last = self.read(link, "JOIN " + link.player)
        order(begin, up, sent)
        order(up, first)
        order(begin, accepted, first)
        if submitted:
            order(begin, submitted, up)
        order(last, bound)
        if actor == "slow":
            order(begin, relay, first)
        status = "Rebound" if prior else "Created"
        login = self.take(f"cr4 login player={link.player} transport={t} status={status}")
        order(bound, login)
        if prior:
            prior.closing_input, prior.closing_send = last, sent
            require(link.session == prior.session and link.generation > prior.generation, "wrong replacement binding")
            order(bound, self.event(prior, "superseded"), login)
        else:
            require(link.session not in self.created, "session reused after offline")
            self.created.add(link.session)
        if submitted and self.wave:
            waiting = self.take(f"cr4 waiting player={link.player} transport={t}")
            order(last, waiting, self.pending, self.release, bound)
            self.waiters.append((waiting, bound))
        receipt, _ = self.response(link, 0, "JOINED " + link.player, sent, login)
        return begin, receipt, login

    def close(self, actor: str, reason: str = "peer-eof", after: int = 0) -> int:
        link = self.live.pop(actor)
        tcp, peak = self.match(rf"tcp closed transport={link.transport} pending=0 peak=(\d+) limit={CONNECTION}")
        require(0 < int(peak[1]) <= CONNECTION, "connection peak")
        offline = self.event(link, reason)
        order(tcp, offline)
        down = self.take(f"cr4 down {link.client}")
        terminal = f"cr4 closed {link.client} reason="
        if reason == "peer-eof":
            closing = self.take(f"cr4 closing {link.client}")
            closed = self.take(terminal + "GracefulShutdown")
            order(after, closing, tcp)
            order(closing, down, closed)
        else:
            closed, _ = self.match(terminal + r"(PeerEof native=0|Reset native=(103|104|10053|10054))")
            order(link.closing_input, tcp)
            order(max(link.closing_input, link.closing_send), down, closed)
            if reason == "overload-close":
                rejected = self.take(f"cr4 rejected player=excess epoch={link.epoch} frame={link.frame} timers=0")
                order(down, rejected, closed)
                order(after, offline)
            else:
                survivor = self.event(self.live["swapB" if actor == "swapA" else "swapC"], "survivor")
                order(after, offline, survivor)
                offline = survivor
        return max(closed, offline)

    def command(self, actor: str, payload: str, *, denied: bool = False,
                after: int = 0, resume: int = 0, full: int = 0) -> tuple[int, int]:
        link = self.live[actor]
        sent, first, last = self.read(link, payload)
        start, cmd = self.match(rf"cr4 command player={link.player} transport={link.transport} request=(\d+) "
                                rf"activity={100*self.wave} payload={re.escape(payload)}")
        req = int(cmd[1])
        order(after, sent)
        order(after, first)
        order(last, start)
        if denied:
            link.closing_input, link.closing_send = start, sent
            rejected = self.event(link, "QueueFull-close", req, len(payload))
            order(start, rejected)
            return rejected, sent
        admitted = self.event(link, "admitted", req, len(payload))
        handled = self.event(link, "handler", req, len(payload))
        reply = "bulk" if payload == "bulk" else "REPLY " + payload
        size = 4194304 if reply == "bulk" else len(reply)
        output = self.event(link, "output", req, size)
        order(start, admitted, output)
        order(start, handled, output)
        if resume:
            order(admitted, resume, handled)
        if reply == "bulk":
            self.bulk = (link, req, sent, output)
            return self.event(link, "send-accepted", req, size+4), output
        if full:
            reserved = self.event(link, "cr4 reserved", req, size)
            order(output, reserved, full)
            output = full
        receipt, _ = self.response(link, req, reply, sent, output)
        return receipt, reserved if full else admitted

    def pings(self, tag: str, **limits) -> tuple[int, int]:
        results = [self.command(a, f"PING {tag} {a}/1/{self.live[a].frame}", **limits) for a in RESIDENTS]
        return max(x[0] for x in results), max(x[1] for x in results)

    def baseline(self, retired: int, after: int = 0) -> None:
        require(set(self.live) == set(RESIDENTS), "incorrect live set")
        if retired:
            reclaimed = self.take(f"cr4 reclaimed retired={retired} residents=2 weak=0 queue=0 bytes=0")
            order(after, reclaimed)
            after = reclaimed
        a, b = (self.live[name] for name in RESIDENTS)
        self.workers = {a.owner, b.owner}
        self.owners = self.workers | {self.c, self.m, self.l}
        require(a.owner == self.n1 and len(self.owners) == 5, "wrong owner topology")
        online = self.take(f"online live=2 retired={retired} commands={21*self.wave} broadcasts=0 "
                           "cancelled=0 pending=0 bytes=0 timers=0")
        order(after, self.event(a, "resident"), self.event(b, "resident"), online)
        for x in (a, b):
            pos = self.take(f"cr4 path player={x.actor} c={self.c} m={self.m} l={self.l} n={x.owner} "
                            f"{x.binding} server={self.server}")
            order(online, pos)

    def cohort(self) -> None:
        grant = self.take(f"cr4 grant wave={self.wave} members=6 retry=0")
        submitted = self.take(f"cr4 submitted wave={self.wave} members=6")
        if self.wave:
            self.waiters = []
            self.pending = self.take("cr4 pending active=9 waiting=6 online=3")
            self.release = self.take("cr4 release-logins active=9 waiting=6 online=3")
            order(submitted, self.pending)
            arrived, _ = self.pings("batch", after=self.pending)
            order(arrived, self.release)
        joins = [self.login(name, submitted=submitted) for name in GROUP]
        order(grant, *(i for i, _, _ in joins), submitted)
        last = max(r for _, r, _ in joins)
        if self.wave:
            order(*(bound for _, bound in sorted(self.waiters, reverse=True)))
            self.pressure(last, True)
        else:
            done = max(self.close(actor, after=last) for actor in GROUP)
            self.baseline(6, done)

    def scopes(self, after: int, paused: bool) -> int:
        pressured = 0
        for _ in range(2):
            row, loop = self.match(rf"tcp loop pending=(\d+) peak=(\d+) limit={LOOP}")
            pending, peak = map(int, loop.groups())
            require(0 < peak <= LOOP and pending <= peak and (paused or not pending), "N budget")
            pressured += pending >= HIGH
            order(after, row)
            after = row
        row, totals = self.match(rf"tcp scopes pressuredLoops={int(paused)} server=(\d+) global=(\d+) peaks=(\d+)/(\d+)")
        order(after, row)
        server, global_, sp, gp = map(int, totals.groups())
        require(pressured == int(paused), "wrong number of saturated workers")
        for n, h, limit in ((server, sp, SERVER), (global_, gp, GLOBAL)):
            require(HIGH <= h <= limit and n <= h and (n >= HIGH if paused else n == 0), "aggregate output")
        return row

    def pressure(self, after: int, paused: bool) -> int:
        s = self.live["slow"]
        same = 1 if s.owner == self.n1 else 2
        totals = self.scopes(after, paused)
        route = self.take(f"ol3 slow={s.transport} owner={s.owner} same={same} other={3-same}")
        pos, sample = self.match(rf"slow transport={s.transport} paused={int(paused)} pending=(\d+) peak=(\d+)")
        order(totals, route, pos)
        pending, peak = map(int, sample.groups())
        require(HIGH <= peak <= CONNECTION and pending <= peak and
                (pending >= HIGH if paused else pending == 0), "slow reader not under expected pressure")
        return pos

    def queue(self, by_bytes: bool) -> None:
        self.step()
        n, size, kind, suffix = (2, 64, "bytes", "b") if by_bytes else (4, 32, "count", "c")
        rejected = self.wave*2 - int(not by_bytes)
        full = f"cr4 full kind={kind} depth={n} bytes={size} rejected={rejected} reserved="
        release = self.take(full+"2")
        confirm = self.take(full+"0")
        resume = self.take(f"cr4 resume-logic rejected={rejected}")
        resident, stored = self.pings("full/" + suffix, full=release)
        entries = [self.command(f"p{i}", f"ECHO p{i}{suffix}".ljust(size//n, "x"), after=stored, resume=resume)
                   for i in range(n)]
        reject, sent = self.command("excess", "deny", denied=True, after=max(x[1] for x in entries))
        retired = self.close("excess", "overload-close", reject)
        old, new = ("swapB", "swapC") if by_bytes else ("swapA", "swapB")
        begin, receipt, login = self.login(new, self.live[old])
        replaced = self.close(old, "late-offline-ignored", login)
        order(max(retired, sent), begin)
        order(max(receipt, replaced), release, resident, confirm)
        order(self.pressure(confirm, True), resume)
        retry, joined, _ = self.login("excess")
        order(max(x[0] for x in entries), retry)
        self.command("excess", "deny", after=joined)

    def cycle(self, wave: int) -> None:
        self.wave = wave
        self.step()
        clock = self.take(f"session clock={100*wave}ms expired=0 online=2")
        begin, joined, _ = self.login("slow")
        order(clock, begin)
        ack, source = self.command("slow", "bulk", after=joined)
        high, values = self.match(r"high-water buffered=(\d+) threshold=65536 pending=(\d+) paused=1")
        order(source, ack, high)
        require(all(HIGH <= int(v) <= CONNECTION for v in values.groups()), "wrong high water")
        self.pressure(max(ack, high), True)
        self.step()
        self.cohort()
        self.queue(False)
        self.queue(True)

        self.step()
        swap, _ = self.command("swapC", f"ECHO swapC/{wave}/1")
        pair, _ = self.pings("reuse", after=swap)
        resume = self.take(f"cr4 resume-slow wave={wave}")
        link, _, _, _ = self.bulk
        receipt = self.frame(link, "bulk", 4194308, "received")
        order(self.pressure(pair, True), resume, self.take(f"cr4 forwarded epoch={wave} frame=2 bytes=4194308"), receipt)
        self.command("slow", f"PING slow/{wave}/2", after=self.pressure(receipt, False))
        self.step()
        for actor in ("slow", *GROUP[:5], "swapC"):
            self.close(actor)
        self.step()
        pair, _ = self.pings("quiet")
        self.baseline(6+11*wave, pair)

    def run(self) -> None:
        self.step()
        _, alice, _ = self.login("alice")
        start, bob, _ = self.login("bob")
        order(alice, start)
        self.baseline(0, bob)
        self.step()
        self.cohort()
        self.cycle(1)
        self.cycle(2)
        self.step()
        closed = max(self.close(actor) for actor in RESIDENTS)
        require(not self.live and len(self.transports) == 30 and self.created == set(range(1, 27)), "wrong lifetime totals")
        released = [self.take(f"cr4 released loop={owner} nodes=0 weak=0 timers=0 bytes=0 exceptions=0") for owner in "CS"]
        exited = self.take("cr4 client-exit")
        offline = self.take("online live=0 retired=30 commands=42 broadcasts=0 cancelled=0 pending=0 bytes=0 timers=0")
        order(*released, exited, offline)
        for actor in RESIDENTS:
            order(self.rows.index(f"cr4 closed player={actor} epoch=1 reason=GracefulShutdown"), released[0])
        order(closed, offline)
        budget = self.take("budget final owners=0 tasks=0 bytes=0")
        order(offline, self.take("stop admitted live=0 outstanding=0 revokedReply=0"),
              self.take("logic accepted=42 handled=42 rejectedStale=0 droppedStale=0"), budget)
        order(self.scopes(budget, False), self.take("owners=4 peers=30 bound=30 commands=42 unicasts=72 "
              "broadcasts=0 cancelled=0 stale=0 Drained remaining=0"),
              self.take("drain observers=3 initial=0 forced=0 backlog=0 workerExits=2"))
        require(not self.unused, "extra events during shutdown")


def verify_burst(text: str, pid: int) -> None:
    rows = text.splitlines()
    require(0 < pid and 2 <= len(rows) <= 3072 and all(0 < len(r) <= 512 for r in rows), "CR4 trace size")
    require(rows[0] == f"cr4 start pid={pid}" and rows[-1] == f"cr4 finished pid={pid}", "wrong process")
    Replay(rows).run()


def verify_diagnostics(trace: str, lines: list[bytes]) -> None:
    resets = re.findall(r"cr4 closed player=(\w+) epoch=(\d+) reason=Reset native=(\d+)", trace)
    require(len(lines) == len(resets), "unexpected burst diagnostics")
    for line, (actor, epoch, native) in zip(lines, resets):
        require(f"TcpConnection error on {actor}#{epoch}: {native} ".encode() in line, "wrong reset")


def verify_burst_evidence(directory: Path) -> dict:
    result = verify_evidence(directory, "CR4", verify_burst)
    for number, run in enumerate(result["runs"], 1):
        errors = directory / f"{number:03}.err"
        require(errors.is_file() and file_digest(errors) == run.get("stderr_sha256"), "changed diagnostics")
        verify_diagnostics(errors.with_suffix(".log").read_text(encoding="utf-8"), errors.read_bytes().splitlines())
    return result
