# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Reconcile independent gateway receipts, bindings and terminal events."""

from __future__ import annotations

import argparse
from collections import Counter, defaultdict
from collections.abc import Iterable
from pathlib import Path
import re
import xml.etree.ElementTree as ET

from verify_ci_evidence_set import GATEWAY_CASES, verify_gateway_junit


class TraceError(ValueError):
    pass


def require(condition: bool, message: str) -> None:
    if not condition:
        raise TraceError(message)


ALICE, BOB = "JOINED alice", "JOINED bob"
SLOW, HEALTHY = "JOINED slow", "JOINED healthy"
BULK = "frame bytes=4194308"
REPLACEMENTS = {"queued", "handler", "management", "owner", "plan", "dispatch", "rebind-stop"}
SCENARIOS = {case.removeprefix("gateway.") for case in GATEWAY_CASES}


# Each tuple lists the wire payloads of one client in order of receipt.
# Empty tuples are significant, e.g. three revoked binding attempts.
def streams(name: str) -> tuple:
    if name in {"queued", "handler", "management", "owner"}:
        return (ALICE,), (BOB, "REPLY healthy"), (ALICE, "REPLY new")
    if name in {"plan", "dispatch"}:
        return (ALICE,), (BOB, "CAST old", "REPLY healthy", "CAST new"), (ALICE, "REPLY new", "CAST new")
    if name == "broadcast-limits":
        return tuple(tuple(f"{prefix}{i}" for i in range(1, 5) for prefix in (first, "ok"))
                     for first in ("old", "b"))
    if name == "framing":
        return tuple((join, *(f"REPLY {prefix}{i}" for i in range(1, 6)), "CAST 11", "CAST 12")
                     for join, prefix in ((ALICE, "a"), (BOB, "b")))
    return {
        "owners": ((ALICE, "REPLY a1", "CAST 1"), (BOB, "REPLY b1", "CAST 1")),
        "binding": ((), (), (), (ALICE, "REPLY good", "REPLY next")),
        "idle": ((ALICE, "REPLY a1", "REPLY a2"), (BOB, "REPLY b1", "REPLY b2", "REPLY b3", "REPLY b4")),
        "slow-reader": ((SLOW, BULK, "REPLY resumed"),
                        (HEALTHY, "REPLY one", "REPLY two", "REPLY three", "REPLY still-live")),
        "queue-tcp": ((HEALTHY, "REPLY first", "REPLY after"), ("JOINED rejected",)),
        "queue-limits": (),
        "handoff": ((ALICE,), (BOB, "REPLY healthy")) * 3,
        "drain-empty": (),
        "drain-idle": ((ALICE,), (BOB,)),
        "drain-output": ((SLOW, BULK), (HEALTHY,)),
        "timeout": ((ALICE,),),
        "upgrade": ((ALICE,),),
        "pending-stop": ((), ("CAST pending",)),
        "rebind-stop": ((ALICE,), (SLOW, BULK), (ALICE, "REPLY fresh")),
        "interrupted": ((ALICE,),),
    }[name]


def verify_receipts(name: str, lines: list[str]) -> None:
    expected = streams(name)
    received = [[] for _ in expected]
    for line in lines:
        if not line.startswith("peer received"):
            continue
        match = re.fullmatch(r"peer received (.+) peer=(\d+) sequence=(\d+)", line)
        require(match is not None, f"{name}: malformed receipt {line}")
        payload, peer, sequence = match.groups()
        index = int(peer) - 1
        require(0 <= index < len(expected), f"{name}: unknown receipt peer {peer}")
        require(int(sequence) == len(received[index]) + 1, f"{name}: duplicate or unordered receipt {line}")
        received[index].append(payload)
    require(tuple(map(tuple, received)) == expected, f"{name}: incorrect receipt stream {received}")


EVENT = re.compile(r"([\w-]+) thread=\d+ session=(\d+) transport=(\d+) generation=(\d+) "
                   r"request=(\d+) bytes=(\d+)")


def verify_online(name: str, lines: list[str], residents: list[tuple[int, int, int]]) -> None:
    # Resident transport IDs, retirements, successful bindings, completed
    # commands, casts and cancelled timers before the next probe.
    checkpoints = {
        "binding": ([], 3, 0, 0, 0, 3),
        "idle": ([2], 1, 2, 5, 0, 0),
        "dispatch": ([2, 3], 1, 3, 1, 1, 1),
    }
    online = [s for s in lines if s.startswith("online ")]
    if name not in checkpoints:
        require(not online and not residents, f"{name}: unexpected online checkpoint")
        return
    live, retired, bound, commands, casts, cancelled = checkpoints[name]
    require(residents == [(peer, 0, 0) for peer in live], f"{name}: wrong resident binding")
    require(online == [
        f"online live={len(live)} retired={retired} commands={commands} broadcasts={casts} "
        f"cancelled={cancelled} pending=0 bytes=0 timers=0"
    ], f"{name}: incorrect online settlement")
    index = lines.index(online[0])
    before, after = lines[:index], lines[index + 1:]
    if name == "idle":
        require("session clock=2200ms expired=1 online=1" in before and
                "session clock=2400ms expired=0 online=1" in after,
                "idle: misplaced online expiry checkpoint")
    if name == "dispatch":
        for event in ("late-offline-ignored thread=", "OfflineSession thread="):
            require(any(s.startswith(event) for s in before), f"dispatch: missing {event} terminal before reuse")
    probe = {"binding": "JOINED alice peer=4", "idle": "REPLY b4 peer=2", "dispatch": "REPLY new peer=3"}[name]
    require(sum(s.startswith("output thread=") for s in before) == commands and
            sum(s.startswith("resident thread=") for s in before) == len(live) and
            sum(s.startswith("bound thread=") for s in before) == bound and
            not any(s.startswith("stop admitted") for s in before) and
            any(s.startswith(f"peer received {probe} ") for s in after) and
            any(s.startswith("admitted thread=") and f" request={commands + 1} " in s for s in after),
            f"{name}: missing post-settlement probe")


def verify_pipeline(name: str, lines: list[str]) -> None:
    bindings = {}
    events = defaultdict(list)
    for line in lines:
        if " thread=" not in line:
            continue
        match = EVENT.fullmatch(line)
        require(match is not None, f"{name}: malformed binding event {line}")
        stage = match[1]
        session, transport, generation, request, size = map(int, match.groups()[1:])
        if stage == "bound":
            require(transport not in bindings and request == size == 0, f"{name}: duplicate binding")
            bindings[transport] = (session, generation)
        require(bindings.get(transport) == (session, generation), f"{name}: wrong binding {line}")
        events[stage].append((transport, request, size))

    peers = streams(name)
    require(set(bindings) == {i for i, p in enumerate(peers, 1) if p}, f"{name}: missing binding")
    verify_online(name, lines, events["resident"])
    replaced = name in REPLACEMENTS
    if replaced:
        require(bindings[1][0] == bindings[3][0] and bindings[1][1] < bindings[3][1],
                f"{name}: invalid replacement binding")
        for key, target in (("replace", 1), ("rebound", 3), ("late-offline-ignored", 1)):
            require(events[key] == [(target, 0, 0)], f"{name}: missing or duplicate {key}")
    # The original request remains associated with its admitting transport,
    # including when the replacement has the same player session.
    admitted = [(peer, request) for peer, request, _ in events["admitted"]]
    # One entry per request ID. The rejected second queue-tcp request never enters logic.
    sources = {
        "owners": [1, 2, 1], "framing": [1] * 5 + [2] * 7, "binding": [4, 4],
        "idle": [1, 2, 1, 2, 2, 2], "slow-reader": [1, 2, 2, 2, 1, 2],
        "queue-tcp": [1, None, 1], "drain-output": [1], "rebind-stop": [1, 2, 3],
        "plan": [2, 3, 2, 2], "dispatch": [2, 3, 2, 2],
    }.get(name, [1, 3, 2] if replaced else [])
    require(admitted == [(p, i) for i, p in enumerate(sources, 1) if p is not None],
            f"{name}: incorrect admission {admitted}")
    for stage, skip in (("handler", name == "queued"), ("output", name in {"queued", "handler"})):
        require([(p, r) for p, r, _ in events[stage]] == admitted[int(skip):], f"{name}: {stage} mismatch")
    stale = int(name in {"queued", "handler"})
    require([s for s in lines if s.startswith("logic accepted=")] == [
        f"logic accepted={len(admitted)} handled={len(events['handler'])} rejectedStale=0 droppedStale={stale}"
    ], f"{name}: missing or incorrect logic terminal")

    sent = defaultdict(list)
    for peer, request, size in events["send-accepted"]:
        sent[peer].append((request, size))
    broadcasts = []
    cast_requests = {"owners": {3}, "framing": {11, 12}, "plan": {1, 4}, "dispatch": {1, 4}}.get(name, set())
    for i, payloads in enumerate(peers, 1):
        sizes = [4194308 if p == BULK else len(p) + 4 for p in payloads if not p.startswith("CAST ")]
        requests = [r for p, r, _ in events["output"] if p == i and r not in cast_requests]
        if replaced and i == 1:
            requests = []
        if payloads:
            requests.insert(0, 0)
        require(len(requests) == len(sizes) and sent[i] == list(zip(requests, sizes)),
                f"{name}: invalid send records on transport {i}")
        casts = [p for p in payloads if p.startswith("CAST ")]
        for seq, payload in enumerate(casts, 1):
            broadcasts.append(f"broadcast-accepted transport={i} sequence={seq} bytes={len(payload) + 4}")

    require(Counter(line for line in lines if line.startswith("broadcast-accepted")) == Counter(broadcasts),
            f"{name}: broadcast target terminal mismatch")
    progress = []
    for index in range(1, len(cast_requests) + 1):
        revoked = int(name in {"plan", "dispatch"} and index == 1)
        scheduled = 1 if name == "plan" and index == 1 else 2
        progress.append(f"broadcast={index} scheduled={scheduled} accepted={2 - revoked} "
                        f"offline={revoked} tasks=0 bytes=0")
    require([s for s in lines if s.startswith("broadcast=")] == progress,
            f"{name}: incorrect broadcast progress terminal")
    for key, cases in (("OfflineSession", {"plan", "dispatch"}), ("owner-drop", {"owner"}),
                       ("management-drop", {"management", "rebind-stop"}),
                       ("handler-return-revoked", {"handler"})):
        require([(p, r) for p, r, _ in events[key]] == ([(1, 1)] if name in cases else []),
                f"{name}: incorrect {key} terminal")
    live = {"drain-empty": 0, "idle": 1, "binding": 1, "queue-tcp": 1}.get(name, 2)
    backlog = int(name in {"rebind-stop", "drain-output"})
    stops = [s for s in lines if s.startswith("stop admitted")]
    stop = re.fullmatch(rf"stop admitted live={live} outstanding=(\d+) revokedReply={int(name == 'rebind-stop')}",
                        stops[0]) if len(stops) == 1 else None
    require(stop is not None, f"{name}: missing or incorrect stop admission")
    # A receipt can precede IOCP completion. Only idle drains require zero
    # at admission. Pressure cases must still hold the high-water backlog.
    outstanding = int(stop[1])
    require((bool(admitted) or outstanding == 0) and (not backlog or outstanding >= 65536),
            f"{name}: incorrect stop backlog")
    require([s for s in lines if s.startswith("drain observers=")] == [
        f"drain observers=3 initial={live} forced=0 backlog={backlog} workerExits=2"
    ], f"{name}: wrong drain terminal")
    budget = f"budget final owners={2 if cast_requests else 0} tasks=0 bytes=0"
    require([s for s in lines if s.startswith("budget final")] == [budget], f"{name}: unsettled budget")
    cancelled, obsolete = (4, 3) if name == "binding" else (int(replaced), 0)
    cleanup = (f"owners=4 peers={len(peers)} bound={len(bindings)} commands={len(admitted)} "
               f"unicasts={len(events['send-accepted'])} broadcasts={len(cast_requests)} "
               f"cancelled={cancelled} stale={obsolete} Drained remaining=0")
    require([s for s in lines if s.startswith("owners=") or "Drained remaining=" in s] == [cleanup],
            f"{name}: inconsistent cleanup")
    require(lines.index(stops[0]) < lines.index(budget) < lines.index(cleanup) < len(lines) - 2 and
            lines[-2].startswith("drain observers="),
            f"{name}: out-of-order cleanup")


def verify_case(name: str, text: str) -> None:
    lines = text.strip().splitlines()
    require(name in SCENARIOS and len(lines) >= 2 and lines[0] == f"gateway scenario={name}" and
            lines[-1] == f"gateway finished={name}", f"{name}: incomplete scenario")
    require(not re.search("Sanitizer|runtime error:|gateway check failed", text), f"{name}: runtime error")
    require(sum(s.startswith("gateway ") for s in lines) == 2, f"{name}: duplicate scenario boundary")
    verify_receipts(name, lines)
    if name == "queue-limits":
        for label in ("count", "bytes", "single"):
            require(sum(s.startswith(f"logic limit={label} recovered=") and s.endswith("depth=0 bytes=0")
                        for s in lines) == 1, f"{name}: missing {label} recovery")
    elif name == "handoff":
        for direction in ("N->M", "L->M", "M->N"):
            require(sum(s.startswith(f"handoff={direction} forced=1 ") and s.endswith("Drained remaining=0")
                        for s in lines) == 1, f"{name}: incomplete {direction}")
    elif name == "broadcast-limits":
        require(lines.count("GW3-03 owners=2 rejected=4 sent=16 Drained remaining=0") == 1,
                f"{name}: incomplete rollback")
    elif name in {"timeout", "upgrade"}:
        reason = "ForcedAfterTimeout" if name == "timeout" else "ForcedByImmediateStop"
        timers = 2 if name == "timeout" else 1
        require([s for s in lines if s.startswith("outcome=")] == [
            f"outcome={reason} initial=1 forced=1 observers=3 disconnected=1 closeInfo=1 "
            f"workerExit=1 timers={timers} remaining=0"], f"{name}: wrong forced terminal")
    elif name == "pending-stop":
        require([s for s in lines if s.startswith("pending ")] == [
            "pending handler-stop accepted=3 queued=1 broadcastTasks=1 broadcastBytes=16",
            "pending committed=2 handled=2 suppressed=2 queuedDrops=1 droppedBytes=7 rejectedStopped=1 depth=0 bytes=0",
            "pending scheduled=2 sent=1 offline=1 tasks=0 bytes=0 sessionShutdown=1 Drained remaining=0",
        ], f"{name}: missing batch or broadcast terminal")
    elif name == "interrupted":
        require(lines.count("GW4 interrupted returned=1 worker=OwnerUnavailable down=1 closed=1 "
                            "retired=1 base=0 pending=0 remaining=0") == 1, f"{name}: missing destruction terminal")
    else:
        verify_pipeline(name, lines)


DISPATCH_CONTROLS = (
    ("peer received CAST new peer=3 ", "receipt"),
    ("rebound thread=", "binding"),
    ("OfflineSession thread=", "terminal"),
    ("online live=", "online"),
)


def check_mutations(trace: str) -> None:
    """Exercise the real dispatch trace including two legal CAST new receipts."""
    verify_case("dispatch", trace)
    lines = trace.splitlines()
    for prefix, error in DISPATCH_CONTROLS:
        matches = [i for i, line in enumerate(lines) if line.startswith(prefix)]
        require(len(matches) == 1, f"missing control input for {error}")
        i = matches[0]
        changed = lines.copy()
        if error == "receipt":
            changed.insert(i, changed[i])
        elif error == "binding":
            changed[i] = re.sub(r"generation=\d+", "generation=0", changed[i])
        else:
            del changed[i]
        try:
            verify_case("dispatch", "\n".join(changed))
        except TraceError as exc:
            if error in str(exc):
                continue
            raise
        raise TraceError(f"negative control accepted: {error}")


def verify_report(path: Path) -> None:
    verify_gateway_junit(path)
    for case in ET.parse(path).getroot().findall(".//testcase"):
        name = case.attrib["name"].removeprefix("gateway.")
        text = case.findtext("system-out") or ""
        if name == "dispatch":
            check_mutations(text)
        else:
            verify_case(name, text)


def verify_mixed(log: Iterable[str], seconds: int) -> tuple[int, int]:
    """Stream one scenario at a time. A partial final cycle invalidates the run."""
    cycles = elapsed = 0
    active = False
    order = []
    seen = []
    current = []
    for raw in log:
        line = raw.rstrip("\r\n")
        if not active:
            require(line == f"mixed cycle={cycles + 1}", "invalid cycle start")
            active = True
            continue
        if line.startswith("gateway scenario="):
            require(not current, "missing scenario terminal")
            current.append(line)
        elif current:
            current.append(line)
            if line.startswith("gateway finished="):
                name = current[0].removeprefix("gateway scenario=")
                verify_case(name, "\n".join(current))
                seen.append(name)
                current.clear()
        else:
            end = re.fullmatch(r"mixed completed=(\d+) elapsed_ms=(\d+)", line)
            require(end is not None and int(end[1]) == cycles + 1, f"invalid cycle end {line}")
            require(set(seen) == SCENARIOS and len(seen) == len(SCENARIOS), "incomplete or duplicate cycle")
            if not order:
                order = seen.copy()
            require(seen == order, f"unexpected scenario order in cycle {cycles + 1}")
            order = order[1:] + order[:1]
            require(int(end[2]) > elapsed, "non-monotonic duration")
            elapsed = int(end[2])
            cycles += 1
            active = False
            seen.clear()
    require(not active and cycles > 0, "empty or incomplete mixed cycle")
    require(elapsed >= seconds * 1000, "short mixed run")
    return cycles, elapsed


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--junit", type=Path)
    source.add_argument("--mixed-log", type=Path)
    parser.add_argument("--minimum-seconds", type=int, default=1800)
    args = parser.parse_args()
    if args.junit:
        verify_report(args.junit)
        print(f"verified {len(SCENARIOS)} gateway scenarios and {len(DISPATCH_CONTROLS)} negative controls")
    else:
        with args.mixed_log.open(encoding="utf-8") as log:
            cycles, elapsed = verify_mixed(log, args.minimum_seconds)
        print(f"verified {cycles} complete cycles, {cycles * len(SCENARIOS)} scenarios, {elapsed} ms")


if __name__ == "__main__":
    main()
