# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Reconcile one OL5 process from wire receipts, lifecycle records and external samples."""

from __future__ import annotations

import argparse
from collections import Counter, defaultdict
import json
from pathlib import Path
import re

from run_gateway_soak import registration
from verify_gateway_churn import BOUND, CONNECTED, section
from verify_gateway_online import OWNERS, file_digest, take
from verify_gateway_pressure import HIGH, CONNECTION, ordered, closed, check_budgets
from verify_gateway_resources import LIMITS, bounded, check_series
from verify_gateway_traces import TraceError, require

RESIDENTS = range(1, 9)
FRAME_BYTES = 4*1024*1024+4
JOIN_BYTES = 192*(512+2048)


class Stream:
    """Retain just eight residents and the current temporary cohort."""

    def __init__(self, initial, port, system):
        match = OWNERS.fullmatch(initial[-10]) if len(initial) >= 10 else None
        require(match and match[5] == port and len(set(match.groups()[:4])) == 4, "initial owners")
        self.identity = match
        self.reset = 10054 if system == "Windows" else 104
        self.owners, self.binding = {}, {}
        self.sequence = Counter()
        self.requests = self.casts = self.last_session = self.last_generation = 0
        self.reconcile(initial, 0, 0)

    def event(self, stage, peer, request=0, size=0):
        owner = self.identity[2 if stage == "handler" else 1]
        if stage == "send-accepted":
            owner = self.owners[peer]
        sid, gen = self.binding[peer]
        return (f"{stage} thread={owner} session={sid} transport={peer} generation={gen} "
                f"request={request} bytes={size}")

    def receipt(self, peer, text):
        self.sequence[peer] += 1
        line = f"peer received {text} peer={peer} sequence={self.sequence[peer]}"
        self.receipts[peer].append(line)
        return line

    def connect(self, rows, new, first):
        connected, bound = [], []
        for row in rows:
            if match := CONNECTED.fullmatch(row):
                peer = int(match[1])
                require(peer in new and match[2] in self.identity.groups()[2:4], "unknown owner")
                if peer <= 2:
                    require(match[2] == self.identity[peer+2], "resident worker")
                self.owners[peer] = match[2]
                connected.append(peer)
                self.events.append(row)
            elif match := BOUND.fullmatch(row):
                sid, peer, gen = map(int, match.groups()[1:])
                require(connected and connected[-1] == peer and gen > self.last_generation,
                        "connection or generation order")
                self.last_generation = gen
                if first and peer >= first+32:
                    require(sid == self.binding[first+2][0], "lost original swap session")
                else:
                    require(sid > self.last_session, "reused session")
                    self.last_session = sid
                bound.append(peer)
                self.binding[peer] = (sid, gen)
        require(list(new) == connected == bound, "missing connection or binding")
        for peer in new:
            i = peer-first
            name = ("resident"+str(peer-1) if not first else
                    {0: "slow", 1: "reset", 2: "swap", 32: "swap", 33: "swap"}.get(i, f"guest{i}"))
            self.sizes[peer] += len(name)+9
            self.events += [self.event("bound", peer), self.event("send-accepted", peer, 0, len(name)+11)]
            ordered(rows, self.event("bound", peer), self.receipt(peer, "JOINED "+name))

    def command(self, rows, peer, value):
        self.requests += 1
        request = self.requests
        self.sizes[peer] += len(value)+4
        cast = value.startswith("CAST ")
        size = 4194304 if value == "bulk" else len(value) + (0 if cast else 6)
        chain = []
        if value.startswith("PING "):
            chain.append(self.event("heartbeat", peer, request, len(value)))
        # L can dequeue before M logs the successful return of submit().
        # Both records precede output on M. Neither orders the other.
        admitted = self.event("admitted", peer, request, len(value))
        chain += [self.event("handler", peer, request, len(value)), self.event("output", peer, request, size)]
        ordered(rows, *chain[:-2], admitted, chain[-1])
        self.events.append(admitted)
        self.events += chain
        if cast:
            self.casts += 1
            for target in RESIDENTS:
                accepted = f"broadcast-accepted transport={target} sequence={self.casts} bytes={size+4}"
                self.events.append(accepted)
                ordered(rows, *chain, accepted)
                ordered(rows, chain[-1], self.receipt(target, value))
            return
        sent = self.event("send-accepted", peer, request, size+4)
        self.events.append(sent)
        receipt = self.receipt(peer, "frame bytes=4194308" if value == "bulk" else "REPLY "+value)
        ordered(rows, *chain, sent)
        ordered(rows, chain[-1], receipt)
        return receipt

    def guests(self, rows, wave, first, label):
        marker = f"ol5 wave={wave}"
        require(rows[0] == marker, "wrong wave")
        self.events.append(marker)
        frame = self.command(rows, first, "bulk")
        pings = [self.command(rows, peer, f"PING {label}-0-{peer-1}") for peer in RESIDENTS]
        # The 32 commands can reach M in either worker order.
        burst = [int(m[1]) for line in rows if (m := re.fullmatch(
            r"admitted thread=\d+ session=\d+ transport=(\d+) generation=\d+ request=\d+ bytes=\d+", line))
                 and first <= int(m[1]) < first+32][1:]
        require(sorted(burst) == list(range(first, first+32)), "incomplete guest burst")
        for peer in burst:
            self.command(rows, peer, f"G{label}-{peer-first}")
        for i in range(2):
            old, new = first+(2 if not i else 32), first+32+i
            revoked = self.event("superseded", old)
            rebound = self.event("rebound", new)
            self.events += [revoked, rebound]
            ordered(rows, self.receipts[old][-1], self.event("bound", new), revoked, rebound,
                    self.event("old-close", old))
            self.command(rows, new, f"R{label}-{i}")
        reclaimed = f"ol5 reclaimed={34*wave} rebounds={2*wave} witnesses=0 guestIndexes=0"
        require(reclaimed in rows, "missing lifecycle reconciliation")
        boundary = rows.index(reclaimed)
        self.events.append(reclaimed)
        close = {}
        budgets, holds, high, resets = [], [], [], []
        for line in rows:
            if line.startswith("tcp closed "):
                peer = closed(line)
                require(peer not in close and first <= peer < first+34, "duplicate or foreign TCP close")
                close[peer] = line
            elif line.startswith(("tcp loop ", "tcp scopes ")):
                budgets.append(line)
            elif m := re.fullmatch(rf"slow transport={first} paused=([01]) pending=(\d+) peak=(\d+)", line):
                paused, pending, peak = map(int, m.groups())
                require(0 <= pending <= peak <= CONNECTION and peak >= HIGH and
                        (pending >= HIGH if paused else not pending), "slow budget mismatch")
                holds.append((paused, line))
            elif m := re.fullmatch(r"high-water buffered=(\d+) threshold=65536 pending=(\d+) paused=1", line):
                require(all(HIGH <= int(n) <= CONNECTION for n in m.groups()), "high water")
                high.append(line)
            elif re.fullmatch(rf"E\d{{4}} .+ TcpConnection.cc:\d+\] TcpConnection error on gateway#{first+1}: "
                              rf"{self.reset} .+", line):
                resets.append(line)
        require(len(close) == 34 and len(budgets) == 9 and len(resets) == len(high) == 1, "load evidence")
        for peer, line in close.items():
            i = peer-first
            stage = "reset" if i == 1 else "old-close" if i in (2, 32) else "peer-eof"
            self.events += [line, self.event(stage, peer)]
            ordered(rows, self.receipts[peer][-1], line, self.event(stage, peer))
            require(rows.index(self.event(stage, peer)) < boundary, "reclamation order")
        require([item[0] for item in holds] == [1, 1, 0], "pause/resume order")
        same = 1 if self.owners[first] == self.owners[1] else 2
        owner = f"ol3 slow={first} owner={self.owners[first]} same={same} other={3-same}"
        for i, (paused, line) in enumerate(holds):
            chunk = budgets[3*i:3*i+3]
            check_budgets(chunk, bool(paused))
            self.events += [*chunk, owner, line]
        self.events += resets + high
        ordered(rows, self.receipts[first+31][0], high[0], holds[0][1], "<load>", *pings,
                holds[1][1], frame, holds[2][1], self.receipts[first][-1],
                self.receipts[first+31][-1], resets[0])
        ordered(rows, self.event("reset", first+1), self.event("bound", first+32))
        self.events.append("<load>")
        return boundary

    def reconcile(self, rows, wave, tick):
        self.sizes, self.events, self.receipts = Counter(), [], defaultdict(list)
        first = 9 + (wave-1)*34 if wave else 0
        new = RESIDENTS if not wave else range(first, first+34) if tick == 1 else ()
        self.connect(rows, new, first)
        if wave:
            label = str(1000+wave)
            if tick == 1:
                reclaimed = self.guests(rows, wave, first, label)
            suffix = label+"-"+str(100+tick)
            for peer in RESIDENTS:
                self.command(rows, peer, f"PING {suffix}-{peer-1}")
            self.command(rows, (tick-1) % 8 + 1, "CAST "+suffix)
        require(rows[-10:] == [self.identity[0], *(self.event("resident", i) for i in RESIDENTS),
                              f"online live=8 retired={34*wave} commands={self.requests} broadcasts={self.casts} "
                              "cancelled=0 pending=0 bytes=0 timers=0"], "resident settlement")
        actual, reads, receipts = [], Counter(), defaultdict(list)
        order = []
        for row in rows[:-10]:
            if match := re.fullmatch(r"read transport=(\d+) bytes=([1-9]\d*)", row):
                reads[int(match[1])] += int(match[2])
            elif match := re.fullmatch(r"peer received .+ peer=(\d+) sequence=\d+", row):
                peer = int(match[1])
                receipts[peer].append(row)
                order.append(peer)
            else:
                actual.append(row)
        require(self.sizes == reads, "input size mismatch")
        require(self.receipts == receipts, "missing, duplicated or misdirected receipt")
        require(Counter(actual) == Counter(self.events), "lifecycle or command mismatch")
        # Peer::expect is synchronous on one coordinator. Worker acceptances
        # and handler/admission logs remain independent of this read order.
        expected = list(RESIDENTS) if not wave else [*RESIDENTS, *RESIDENTS]
        if tick == 1:
            guests = range(first, first+32)
            expected = [*guests, *RESIDENTS, first, *guests, first+32, first+32,
                        first+33, first+33, *expected]
            require(rows.index(receipts[8][-1]) < reclaimed, "reclamation order")
            for peer in new:
                del self.binding[peer], self.owners[peer], self.sequence[peer]
        require(order == expected, "coordinator receipt order")

    def drain(self, lines, waves):
        peers = 8 + 34*waves
        require(take(lines) == "stop admitted live=8 outstanding=0 revokedReply=0", "stop admission")
        logic = f"logic accepted={self.requests} handled={self.requests} rejectedStale=0 droppedStale=0"
        tail = [take(lines) for _ in range(9)]
        require(tail.count(logic) == 1 and sorted(closed(r) for r in tail if r != logic) == list(RESIDENTS),
                "resident or logic retirement")
        require(take(lines) == "budget final owners=2 tasks=0 bytes=0", "final broadcast budget")
        check_budgets([take(lines) for _ in range(3)], False)
        require(take(lines) == f"owners=4 peers={peers} bound={peers} commands={self.requests} "
                f"unicasts={peers+self.requests-self.casts} broadcasts={self.casts} "
                "cancelled=0 stale=0 Drained remaining=0", "final accounting")
        require(take(lines) == "drain observers=3 initial=8 forced=0 backlog=0 workerExits=2", "drain outcome")


def samples(rows, run, profile, stats):
    """Consume all periodic observations, even during the final drain."""
    period = profile["period_ms"]*1000
    last = periodic = ticket = 0
    final = profile["waves"]*(profile["ticks"]+1)+1
    for seq, line in enumerate(rows):
        row = json.loads(line)
        require(all(type(row[k]) is int for k in ("pid", "seq", "us", "ticket")) and
                (row["pid"], row["seq"]) == (run["pid"], seq), "sample identity")
        us = row["us"]
        require(last < us and us*1000 <= run["end_ns"]-run["begin_ns"] and ticket <= final,
                "sample clock or trailing data")
        last = us
        values = row["values"]
        require(values.keys() == profile["caps"].keys(), "missing native metric")
        for key, limit in profile["caps"].items():
            require(type(values[key]) is int and 0 < values[key] <= limit, "native resource limit")
            stats["peak"][key] = max(stats["peak"][key], values[key])
        if seq == 0:
            origin = us
        # Once the last quiet ticket is acknowledged, the four loop
        # threads and the resident frame can disappear during drain.
        if ticket < final:
            require(values["threads"] >= 5, "missing threads")
            if profile["system"] == "Windows":
                require(values["private"] >= FRAME_BYTES, "missing private commit")
        if row["ticket"] == -1:
            periodic += 1
            delay = us-origin-periodic*period
            require(ticket and 0 <= delay <= profile["jitter_ms"]*1000, "periodic gap")
            stats["max_delay_us"] = max(stats["max_delay_us"], delay)
            continue
        require(row["ticket"] == ticket and us-origin < (periodic+1)*period, "missing sample")
        ticket += 1
        yield us, values
    require(periodic and ticket == final+1, "incomplete samples")
    stats.update(periodic=periodic, samples=ticket+periodic)


def resources(raw, profile, stats, values, kind, tick, wave):
    data = {}
    for field in raw.split():
        key, _, text = field.partition("=")
        require(key not in data and re.fullmatch(r"\d+(?:/\d+)*", text), "invalid resource snapshot")
        data[key] = list(map(int, text.split("/")))
    load = kind == "load"
    if "storage" in profile and kind != "start":
        slots = data.pop("storage", [])
        require(len(slots) == 6, "storage ledger")
        a, b, x, y, p, q = slots
        prior = stats.get("storage_peak", [0, 0])
        require(a <= p <= 192 and b <= q <= 192 and p >= prior[0] and q >= prior[1]
                and 192*a <= x <= 512*a and 513*b <= y <= 2048*b, "storage bounds")
        if load:
            require(min(a, b) >= 32, "inactive storage")
            stats["storage_load"] = slots[:4]
        else:
            # Admission has closed. Neither slab may gain a new peak,
            # and temporary slots and requested bytes must fall together.
            da, db, dx, dy = (held-v for v, held in zip(slots[:4], stats["storage_load"]))
            require([p, q] == prior and da > 0 and db > 0 and
                    192*da <= dx <= 512*da and 513*db <= dy <= 2048*db, "storage recovery")
            if wave >= profile["warmup"]:
                require(slots[:4] == stats.setdefault("storage_baseline", slots[:4]), "storage retention")
        stats["storage_peak"] = [p, q]
        if "private" in values:
            require(values["private"] >= FRAME_BYTES+JOIN_BYTES, "missing private commit")
    if kind == "quiet" and profile["system"] == "Windows":
        heap = data.pop("heap", [])
        minimum = FRAME_BYTES + (JOIN_BYTES if "storage" in profile else 0)
        require(len(heap) == 2 and minimum <= heap[0] <= heap[1] <= profile["caps"]["private"], "heap")
        values.update(heap_allocated=heap[0], heap_committed=heap[1])
    require(data.keys() == {"live", "input", "queue", "cast", "output", "observer", "phase", *LIMITS},
            "resource schema")
    require(data["live"] == ([40]*3 if load else [8]*3) and data["input"] == [0]*4 and
            data["queue"] == [0]*3 and data["cast"] == [0]*2, "unsettled logical resources")
    pending = data["output"]
    require(len(pending) == 4 and (min(pending) >= HIGH if load else not any(pending)) and
            bounded(pending, data["outputPeak"]), "pending output")
    obs = data["observer"]
    maps = 8 if tick or wave > 1 else 0
    # Capacities cover the two transport witness vectors plus player,
    # guest and progress entries. Pruning clears entries, not capacity.
    require(len(obs) == 7 and 2*obs[0]+obs[4]+obs[1]+obs[2] <= obs[3] <= profile["max_slots"] and
            obs[3] >= stats["slots"] and
            obs[:3] == ([40, 32, 0] if load else [8, 0, 0]) and
            obs[4:] == [40 if load else 8, maps, maps], "observer retention")
    stats["slots"] = max(stats["slots"], obs[3])
    phase = data["phase"]
    expected = ([40, 40, 40, 32, 0, 112] if load else [40, 40, 42, 34, 1, 118] if tick == 1 else
                [8, 8, 8, 0, int(bool(tick)), 16])
    require(len(phase) == 8 and phase[:2]+phase[4:] == expected and
            int(bool(wave)) <= phase[2] <= (32 if tick == 1 else 1) and
            phase[3] <= profile["max_framing"], "phase high water")
    limits = dict(queuePeak=[32, 246], castPeak=[1, 68, 2, 136], outputPeak=LIMITS["outputPeak"])
    for key, limit in limits.items():
        peak = data[key]
        # Only the peak over currently live connections can decrease.
        begin = int(key == "outputPeak")
        require(len(peak) == len(limit) and bounded(peak, limit) and
                bounded(stats.get(key, peak)[begin:], peak[begin:]), "budget high water")
        if key == "queuePeak" and wave:
            require(peak[0] and peak[1] >= 4, "budget high water")
        if key == "outputPeak":
            require(min(peak) > 0, "budget high water")
        if key == "castPeak" and maps:
            require(peak == limit, "missing eight-way dispatch")
    for key in [*limits, "phase"]:
        stats[key] = list(map(max, stats.get(key, data[key]), data[key]))
    if tick:
        stats["quiet"][tick-1].append(dict(values, slots=obs[3]))


def trend_violations(profile, quiet, slots):
    failures = []
    for tick, observations in enumerate(quiet, 1):
        measured = observations[profile["warmup"]-1:]
        require(all(r["slots"] == slots for r in measured), "observer growth")
        for name in profile["allowance"]:
            series = [r[name] for r in measured]
            try:
                check_series(profile, name, series, series[0])
            except TraceError as error:
                # Locate the first failing prefix with the same OL4 test,
                # retaining the whole series for independent replay.
                lo, hi = 1, len(series)
                while lo < hi:
                    mid = (lo + hi)//2
                    try:
                        check_series(profile, name, series[:mid], series[0])
                    except TraceError:
                        hi = mid
                    else:
                        lo = mid + 1
                failures.append(f"tick {tick}, first failing wave {lo+profile['warmup']-1}: {error}")
    return failures


def replay(log, series, run, profile):
    stats = dict(peak=dict.fromkeys(profile["caps"], 0), slots=0, max_delay_us=0,
                 max_gap_ms=0, quiet=[[] for _ in range(profile["ticks"])])
    native = samples(series, run, profile, stats)
    ticks, waves = profile["ticks"], profile["waves"]
    ticket = 0
    previous = origin = None

    def observe(row, kind, wave=0, tick=0):
        nonlocal ticket, previous, origin
        match = re.fullmatch(rf"ol4 sample={ticket} point={kind} ms=(\d+)(.*)", row)
        require(match, "missing or misplaced checkpoint")
        measurement = next(native, None)
        require(measurement, "missing external observation")
        us, values = measurement
        ms = int(match[1])
        if not ticket:
            origin = us-ms*1000
        require(abs(us-ms*1000-origin) <= profile["jitter_ms"]*1000, "observer clock disagreement")
        if previous:
            gap = ms-previous[0]
            require(0 <= gap <= profile["max_gap_ms"], "resident stalled")
            stats["max_gap_ms"] = max(stats["max_gap_ms"], gap)
        ticket += 1
        previous = ms, us
        if kind == "end":
            require(not match[2], "terminal snapshot")
        else:
            resources(match[2], profile, stats, values, kind, tick, wave)

    require(take(log) == f"ol5 pid={run['pid']} waves={waves} ticks={ticks} residents=8 guests=32",
            "run declaration")
    server = re.fullmatch(r"ol server starts=1 port=(\d+)", take(log))
    require(server and 0 < int(server[1]) <= 65535, "server start")
    state = Stream(section(log), server[1], profile["system"])
    observe(take(log), "start")
    for wave in range(1, waves+1):
        begin = previous
        for tick in range(1, ticks+1):
            block = section(log)
            if tick == 1:
                loads = [i for i, row in enumerate(block) if row.startswith("ol4 ")]
                require(len(loads) == 1, "missing load sample")
                observe(block[loads[0]], "load", wave)
                block[loads[0]] = "<load>"
            state.reconcile(block, wave, tick)
            observe(take(log), "quiet", wave, tick)
            require(previous[0]-begin[0] >= tick*profile["tick_ms"], "premature resident pulse")
        if wave == profile["warmup"]:
            start = previous
    elapsed, external = previous[0]-start[0], previous[1]-start[1]
    minimum = (waves-profile["warmup"])*ticks*profile["tick_ms"]
    require(elapsed >= minimum and external >= minimum*1000, "short measured duration")
    state.drain(log, waves)
    observe(take(log), "end")
    require(next(log, None) is None and next(native, None) is None, "unexpected trailing evidence")
    # Keep the whole lifecycle report on a trend rejection. A completed
    # capture and even a successful drain are insufficient for acceptance.
    stats["violations"] = trend_violations(profile, stats["quiet"], stats["slots"])
    stats.pop("storage_load", None)
    count = waves-profile["warmup"]
    stats.update(measured_ms=elapsed, external_us=external, waves=count, lifecycles=count*34,
                 replacements=count*2, resets=count, broadcasts=count*ticks,
                 commands=count*(43+9*ticks), residents=8, max_guests=32,
                 owners=list(state.identity.groups()), pid=run["pid"], smoke=profile["smoke"])
    return stats


def inspect_capture(directory: Path, smoke=False):
    contract = directory/"policy.json"
    profile = json.loads(contract.read_bytes())
    folder = directory/"measured"
    run = json.loads((folder/"run.json").read_bytes())
    trace, series = folder/"pressure.log", folder/"samples.jsonl"
    require(type(profile["smoke"]) is bool and profile["smoke"] == smoke and
            profile == registration(profile["system"], run["binary_sha256"], smoke, "storage" in profile) and
            re.fullmatch("[0-9a-f]{64}", run["binary_sha256"]) and
            run["rounds"] == profile["waves"] and type(run["pid"]) is int and run["pid"] > 0 and
            type(run["begin_ns"]) is type(run["end_ns"]) is int and 0 < run["begin_ns"] < run["end_ns"],
            "invalid policy, build or run")
    require(run["contract_sha256"] == file_digest(contract) and run["trace_sha256"] == file_digest(trace)
            and run["samples_sha256"] == file_digest(series), "capture digest")
    # The OS-specific reset diagnostic may use the local console encoding.
    with trace.open(encoding="latin1") as log, series.open(encoding="ascii") as rows:
        return replay(log, rows, run, profile)


def verify(directory: Path, smoke=False):
    report = inspect_capture(directory, smoke)
    require(not report["violations"], "\n".join(report["violations"]))
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--evidence-dir", type=Path, required=True)
    parser.add_argument("--smoke", action="store_true")
    args = parser.parse_args()
    report = inspect_capture(args.evidence_dir, args.smoke)
    print(json.dumps({k: v for k, v in report.items() if k != "quiet"}, indent=2))
    if report["violations"]:
        raise SystemExit(1)
