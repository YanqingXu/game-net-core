# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""OL5.1 diagnostic replay. Never substitutes for verify_gateway_soak."""

import argparse
from dataclasses import dataclass
import json
from pathlib import Path
import re
import subprocess

from run_gateway_soak import registration
from verify_gateway_churn import section
from verify_gateway_online import file_digest, take
from verify_gateway_soak import Stream, resources
from verify_gateway_traces import require


@dataclass
class Snapshot:
    ticket: int
    threads: frozenset
    root: frozenset
    other: tuple
    guarded_bytes: int
    private: int
    working_set: int
    residual: int
    heap: tuple


def numbers(line, prefix):
    require(line.startswith(prefix) and re.fullmatch(r"\d+( \d+)*", line[len(prefix):]),
            f"invalid {prefix}record")
    return list(map(int, line[len(prefix):].split()))


class PageHistory:
    """Replay the common PageProbe stream for an entire process lifetime."""

    def __init__(self, pid, residents, final):
        self.pid = pid
        self.residents = residents
        self.final = final
        self.last_thread = 0
        self.persistent = set()
        self.previous = frozenset()
        self.ticket = 0

    def read(self, line, lines):
        ticket, process, page, root, *threads = numbers(line.strip(), "pages begin ")
        # PageProbe registers the default heap first. Thread ordinals are
        # issued once per (tid, creation time), in order of first sight.
        minimum = 1 if ticket == self.final else self.residents
        require(ticket == self.ticket <= self.final and self.pid == process > 0 and page == 4096 and root == 1 and
                minimum <= len(set(threads)) == len(threads) <= 32 and
                min(threads) > 0 and max(threads) <= 256, "page identity")
        for thread in threads:
            if thread > self.last_thread:
                require(thread == self.last_thread+1, "invalid thread lifetime")
                self.last_thread = thread
            else:
                require(thread in self.previous, "resurrected thread lifetime")
        if ticket == 0:
            self.persistent.update(threads)
        self.persistent.intersection_update(threads)
        require(len(self.persistent) >= minimum, "missing persistent threads")
        total = 0
        ends, spans, home, guards = {}, [], set(), set()
        row = take(lines)
        while row.startswith("pages range "):
            region, first, count, guard = numbers(row, "pages range ")
            require(1 <= region <= 4096 and guard in (0, 1) and first >= ends.get(region, 0) and
                    0 < count <= 32768-total, "invalid committed range")
            total += count
            ends[region] = first+count
            if region == root:
                home.update(range(first, first+count))
            else:
                spans.append((region, first, count, guard))
                if guard:
                    guards.add(region)
            row = take(lines)
        end, pages, private, working = numbers(row, "pages end ")
        require(end == ticket and pages == total and home and private >= total*page and working,
                "inconsistent private commit")
        self.previous = frozenset(threads)
        self.ticket += 1
        return Snapshot(ticket, self.previous, frozenset(home), tuple(sorted(spans)),
                        sum(n*page for r, _, n, _ in spans if r in guards),
                        private, working, private-total*page, ())


def observations(lines, pid, waves, ticks, bounded, rows):
    policy = registration("Windows", "0"*64, False, bounded)
    stats = dict(slots=0, quiet=[[] for _ in range(ticks)])
    previous_ms = wave_start = 0
    history = PageHistory(pid, 5, (ticks+1)*waves+1)
    for line in lines:
        if not line.startswith("pages "):
            require(not line.startswith("ol4 "), "unpaired diagnostic ticket")
            yield line
            continue
        snapshot = history.read(line, lines)
        ticket = snapshot.ticket
        raw = take(lines)
        wave, tick = divmod(ticket-1, ticks+1) if ticket else (-1, 0)
        kind = "start" if not ticket else "end" if wave == waves else "quiet" if tick else "load"
        match = re.fullmatch(rf"ol4 sample={ticket} point={kind} ms=(\d+)(.*)", raw)
        require(match, "unpaired diagnostic checkpoint")
        ms = int(match[1])
        if kind == "load":
            wave_start = previous_ms
        interval = 500 if ticks == 2 else policy["tick_ms"]
        require(ms >= previous_ms and (not tick or ms-wave_start >= tick*interval),
                "invalid diagnostic clock")
        previous_ms = ms
        values = dict(private=snapshot.private)
        if kind != "end":
            resources(match[2], policy, stats, values, kind, tick, wave+1)
        else:
            require(not match[2], "unexpected end data")
        snapshot.heap = tuple(values.get(k) for k in ("heap_allocated", "heap_committed"))
        rows.append(snapshot)
        yield raw + "\n"


def transition(before, after):
    added = len(after.root-before.root)
    removed = len(before.root-after.root)
    return dict(private_delta=after.private-before.private, added=added, removed=removed,
                other_unchanged=before.other == after.other, heap_unchanged=before.heap == after.heap,
                appeared=sorted(after.threads-before.threads), disappeared=sorted(before.threads-after.threads),
                guarded_delta=after.guarded_bytes-before.guarded_bytes,
                residual_delta=after.residual-before.residual)


def explain(rows, ticks):
    # Compare the same quiet position across consecutive waves, not a
    # transition from a loaded sample into a quiet one.
    quiet = rows[2:-1:ticks+1]
    changes = []
    for wave, (a, b) in enumerate(zip(quiet, quiet[1:]), 2):
        step = transition(a, b)
        if (a.threads == b.threads and a.heap == b.heap and a.other == b.other
                and a.residual == b.residual and step["private_delta"]):
            require(step["private_delta"] == 4096*(step["added"]-step["removed"]), "unexplained delta")
            changes.append(dict(wave=wave, **step))
    events = [dict(ticket=b.ticket, **transition(a, b)) for a, b in zip(rows, rows[1:])
              if a.threads != b.threads]
    return dict(samples=len(rows), ticks=ticks, diagnostic_only=True, thread_transitions=events,
                matched_changes=changes, first_quiet=[
                    dict(wave=w, private=r.private, working_set=r.working_set, heap=r.heap,
                         threads=sorted(r.threads), root_pages=len(r.root), guarded=r.guarded_bytes,
                         residual=r.residual) for w, r in enumerate(quiet, 1)])


def verify(path, short=False, bounded=False):
    ticks = 2 if short else 18
    rows = []
    with path.open(encoding="latin1") as source:
        match = re.fullmatch(rf"ol5 pid=(\d+) waves=102 ticks={ticks} residents=8 guests=32", take(source))
        require(match, "invalid diagnostic declaration")
        log = observations(source, int(match[1]), 102, ticks, bounded, rows)
        server = re.fullmatch(r"ol server starts=1 port=(\d+)", take(log))
        require(server, "missing server")
        state = Stream(section(log), server[1], "Windows")
        require(take(log).startswith("ol4 sample=0 "), "missing start")
        for wave in range(1, 103):
            for tick in range(1, ticks+1):
                block = section(log)
                if tick == 1:
                    load = [i for i, row in enumerate(block) if row.startswith("ol4 ")]
                    require(len(load) == 1, "missing load")
                    block[load[0]] = "<load>"
                state.reconcile(block, wave, tick)
                require(" point=quiet " in take(log), "missing quiet")
        state.drain(log, 102)
        require(" point=end " in take(log) and next(log, None) is None and
                len(rows) == 102*(ticks+1)+2, "incomplete diagnostic")
    return explain(rows, ticks)


def capture(build, path, short, bounded):
    cache = (build/"CMakeCache.txt").read_text(encoding="utf8").splitlines()
    for key, enabled in [("PAGE_PROBE", True), ("PAGE_PROBE_SHORT", short), ("SOAK_STORAGE", bounded),
                         ("ALLOCATION_PROBE", False)]:
        require(f"GATEWAY_{key}:BOOL={'ON' if enabled else 'OFF'}" in cache, "wrong probe build")
    binary = build/"gateway_consumer.exe"
    digest = file_digest(binary)
    with path.open("xb") as output:
        subprocess.run([binary, "--probe-pages", "102"], input=b"\n"*(308 if short else 1940),
                       stdout=output, stderr=subprocess.STDOUT, timeout=300 if short else 4000, check=True)
    require(file_digest(binary) == digest, "probe changed")
    return digest


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("path", type=Path)
    parser.add_argument("--build-dir", type=Path, help="capture before replay")
    parser.add_argument("--short", action="store_true")
    parser.add_argument("--bounded", action="store_true")
    args = parser.parse_args()
    binary = capture(args.build_dir, args.path, args.short, args.bounded) if args.build_dir else None
    print(json.dumps(dict(binary=binary, trace=file_digest(args.path),
                          **verify(args.path, args.short, args.bounded)), indent=2))
