# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Stream and reconcile one uninterrupted installed gateway run (OL1)."""

from __future__ import annotations

import argparse
from collections import Counter
from collections.abc import Iterable, Iterator
import hashlib
import json
import math
from pathlib import Path
import re

from verify_gateway_traces import SCENARIOS, TraceError, require

OWNERS = re.compile(r"ol owners m=(\d+) l=(\d+) n1=(\d+) n2=(\d+) port=(\d+) progress=0 batches=0")
BIND = re.compile(r"bound thread=(\d+) session=(\d+) transport=([12]) generation=(\d+) request=0 bytes=0")
READ = re.compile(r"read transport=([12]) bytes=([1-9]\d*)")


def check_command_order(events: Iterable[str]) -> None:
    """Check a reconciled window, round or phase with unique request IDs."""
    # M can log admission before or after L starts handling. M cannot run
    # the posted output until both have happened. Revoked work has no output.
    admitted, handled = set(), set()
    for row in events:
        if not row.startswith(("admitted ", "handler ", "output ")):
            continue
        request = row.split(" request=", 1)[1].split()[0]
        if row.startswith("admitted "):
            admitted.add(request)
        elif row.startswith("handler "):
            handled.add(request)
        else:
            require(request in admitted and request in handled, f"command order at request {request}")


def take(lines: Iterator[str]) -> str:
    line = next(lines, None)
    require(line is not None and len(line) <= 512, "missing or oversized online record")
    return line.rstrip("\r\n")


def checkpoint(lines: Iterator[str], window: int) -> list[str]:
    records = []
    # Read segmentation can vary. Even a read per byte fits this bound.
    for _ in range(256):
        line = take(lines)
        records.append(line)
        if line.startswith("online "):
            require(line == f"online live=2 retired=0 commands={5*window} broadcasts={window} "
                            "cancelled=0 pending=0 bytes=0 timers=0", f"window {window}: unsettled baseline")
            return records
    raise TraceError("online record limit exceeded")


def verify_online_run(log: Iterable[str], seconds: int, pid: int) -> tuple[int, int]:
    lines = iter(log)
    require(seconds > 0 and pid > 0, "invalid run identity")
    require(take(lines) == f"ol start pid={pid} seconds={seconds}", "unexpected online process")
    server = re.fullmatch(r"ol server starts=1 port=(\d+)", take(lines))
    require(server is not None and 0 < int(server[1]) <= 65535, "missing server start")
    initial = checkpoint(lines, 0)
    require(len(initial) >= 4, "incomplete resident setup")
    owners = OWNERS.fullmatch(initial[-4])
    require(owners is not None and owners[5] == server[1] and len(set(owners.groups()[:4])) == 4,
            "invalid management, logic or network owners")
    management, logic, net1, net2, _ = owners.groups()
    bindings = {}
    for row in initial:
        bound = BIND.fullmatch(row)
        if bound:
            require(bound[1] == management and int(bound[2]) > 0 and int(bound[4]) > 0, "invalid initial binding")
            bindings[int(bound[3])] = (bound[2], bound[4])
    require(set(bindings) == {1, 2} and bindings[1][0] != bindings[2][0], "missing distinct bindings")

    def event(stage: str, peer: int, request: int, size: int) -> str:
        thread = management
        if stage == "handler":
            thread = logic
        if stage == "send-accepted":
            thread = net1 if peer == 1 else net2
        session, generation = bindings[peer]
        return (f"{stage} thread={thread} session={session} transport={peer} "
                f"generation={generation} request={request} bytes={size}")

    def reconcile(records: list[str], window: int) -> None:
        require(records[-4:-1] == [owners[0], event("resident", 1, 0, 0), event("resident", 2, 0, 0)],
                f"window {window}: changed instance, owner, binding or retained history")
        expected, receipts = [], []
        input_bytes = Counter()
        for peer, player in ((1, "alice"), (2, "bob")):
            if not window:
                input_bytes[peer] = len("JOIN " + player) + 4
                expected.extend([event("bound", peer, 0, 0),
                                 event("send-accepted", peer, 0, len("JOINED " + player) + 4)])
                receipts.append(f"peer received JOINED {player} peer={peer} sequence=1")
                continue
            for offset, prefix in ((0, "PING "), (2, "")):
                payload = f"{prefix}{player[0]}{window}"
                request = 5 * (window - 1) + offset + peer
                input_bytes[peer] += len(payload) + 4
                if prefix:
                    expected.append(event("heartbeat", peer, request, len(payload)))
                expected.extend([event("admitted", peer, request, len(payload)),
                                 event("handler", peer, request, len(payload)),
                                 event("output", peer, request, len(payload) + 6),
                                 event("send-accepted", peer, request, len(payload) + 10)])
                seq = 3 * window - 1 + offset // 2
                receipts.append(f"peer received REPLY {payload} peer={peer} sequence={seq}")
            size = len(f"CAST {window}")
            expected.append(f"broadcast-accepted transport={peer} sequence={window} bytes={size+4}")
            receipts.append(f"peer received CAST {window} peer={peer} sequence={3*window+1}")
        if window:
            size = len(f"CAST {window}")
            input_bytes[1] += size + 4
            expected.extend(event(stage, 1, 5 * window, size) for stage in ("admitted", "handler", "output"))

        # Different owners can interleave. Each peer must still see its own
        # frames in wire order, independently of send completion ordering.
        events, reads, received = [], Counter(), []
        for row in records[:-4]:
            read = READ.fullmatch(row)
            if read:
                reads[int(read[1])] += int(read[2])
            elif row.startswith("peer received "):
                received.append(row)
            else:
                events.append(row)
        require(reads == input_bytes, f"window {window}: incorrect input bytes")
        require(Counter(events) == Counter(expected), f"window {window}: event or terminal mismatch")
        check_command_order(events)

        def by_peer(row: str) -> str:
            return row.split(" peer=")[-1].split(" ")[0]

        require(sorted(received, key=by_peer) == receipts, f"window {window}: incorrect receipt stream")

    reconcile(initial, 0)
    require(take(lines) == "ol ready", "missing online readiness")
    window = elapsed = 0
    while elapsed < seconds * 1000:
        window += 1
        require(take(lines) == f"ol window={window}", "missing or restarted window")
        reconcile(checkpoint(lines, window), window)
        end = re.fullmatch(rf"ol completed={window} elapsed_ms=(\d+)", take(lines))
        require(end is not None and 250 <= int(end[1]) - elapsed <= 5000, "invalid window time")
        elapsed = int(end[1])

    total = 5 * window
    for terminal in (
        "stop admitted live=2 outstanding=0 revokedReply=0",
        f"logic accepted={total} handled={total} rejectedStale=0 droppedStale=0",
        "budget final owners=2 tasks=0 bytes=0",
        f"owners=4 peers=2 bound=2 commands={total} unicasts={2+4*window} broadcasts={window} "
        "cancelled=0 stale=0 Drained remaining=0",
        "drain observers=3 initial=2 forced=0 backlog=0 workerExits=2",
        f"ol finished pid={pid} windows={window}",
    ):
        require(take(lines) == terminal, "missing or incorrect final settlement")
    require(next(lines, None) is None, "extra data after online drain")
    return window, elapsed


def file_digest(path: Path) -> str:
    actual = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(65536), b""):
            actual.update(chunk)
    return actual.hexdigest()


def verified_identity(directory: Path) -> dict:
    """Both persistent modes use the same isolated installed consumer."""
    start = json.loads((directory / "start.json").read_text(encoding="utf-8"))
    result = json.loads((directory / "verified.json").read_text(encoding="utf-8"))
    inventory = json.loads((directory / "inventory.json").read_bytes())["tests"]
    names = start["scenarios"]
    require(len(names) == len(SCENARIOS) == len(inventory) and set(names) == SCENARIOS,
            "unexpected gateway inventory")
    executable = inventory[0]["command"][0]
    require(all(test["name"] == "gateway." + name and test["command"] == [executable, name]
                for test, name in zip(inventory, names)), "inconsistent consumer commands")
    require(re.fullmatch(r"[0-9a-f]{64}", start["binary_sha256"]) is not None and
            all(start[key] == result[key] for key in ("binary_sha256", "scenarios", "started_unix")),
            "inconsistent run identity")
    require(type(result["pid"]) is int and result["pid"] > 0, "invalid process")
    require(math.isfinite(result["wall_seconds"]) and 0 < result["process_seconds"] <= result["wall_seconds"],
            "invalid supervisor duration")
    return result


def verify_evidence(directory: Path, *, smoke: bool = False) -> dict:
    """Replay saved output. Never promote short consumer checks to OL1."""
    result = verified_identity(directory)
    seconds, pid = result["seconds"], result["pid"]
    require(type(seconds) is int and type(pid) is int and seconds > 0 and pid > 0, "invalid duration or PID")
    require(result["mode"] == ("smoke" if smoke else "OL1") and (seconds < 600) == smoke,
            "wrong duration profile")
    path = directory / "online.log"
    require(result["log_sha256"] == file_digest(path), "online log digest mismatch")
    with path.open(encoding="utf-8") as stream:
        windows, elapsed = verify_online_run(stream, seconds, pid)
    wall = result["process_seconds"]
    require(math.isfinite(result["wall_seconds"]) and seconds <= wall <= result["wall_seconds"] and
            elapsed <= wall * 1000 + 1, "inconsistent supervisor time")
    require((windows, elapsed) == (result["windows"], result["elapsed_ms"]), "incorrect online totals")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--evidence-dir", type=Path, required=True)
    parser.add_argument("--smoke", action="store_true", help="verify a separate short run only")
    args = parser.parse_args()
    report = verify_evidence(args.evidence_dir, smoke=args.smoke)
    print(f"verified {report['mode']}: {report['windows']} online windows in {report['elapsed_ms']} ms")
