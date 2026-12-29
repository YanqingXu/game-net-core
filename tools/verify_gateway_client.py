# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Reconcile one installed CR1 process from both ends of each TCP stream."""

from __future__ import annotations

from collections import Counter
import hashlib
import json
from pathlib import Path
import re
import xml.etree.ElementTree as ET

from verify_gateway_online import READ, check_command_order, file_digest
from verify_gateway_traces import SCENARIOS, require


PLAYERS = ("alice", "bob")
PATH = re.compile(r"cr1 path player=(alice|bob) c=(\d+) m=(\d+) l=(\d+) n=(\d+) "
                  r"session=([1-9]\d*) transport=([12]) generation=([1-9]\d*) server=([1-9]\d*)")
UP = re.compile(r"cr1 up player=(alice|bob) epoch=1 port=([1-9]\d*) server=(\d+) thread=(\d+)")


def consumer_binary(inventory: Path) -> str:
    tests = json.loads(inventory.read_bytes())["tests"]
    require(len(tests) == len(SCENARIOS) and {t["name"] for t in tests} == {"gateway." + s for s in SCENARIOS},
            "unexpected gateway selection")
    executable = tests[0]["command"][0]
    require(all(t["command"] == [executable, t["name"].removeprefix("gateway.")] for t in tests),
            "inconsistent consumer executable")
    return executable


def verify_client(text: str, pid: int) -> None:
    rows = text.splitlines()
    require(pid > 0 and 2 <= len(rows) <= 512 and all(0 < len(r) <= 512 for r in rows),
            "invalid CR1 record count or size")
    require(rows[0] == f"cr1 start pid={pid}" and rows[-1] == f"cr1 finished pid={pid}", "wrong CR1 process")
    paths, sockets = {}, {}
    for row in rows:
        path, up = PATH.fullmatch(row), UP.fullmatch(row)
        if path:
            paths[path[1]] = path
        if up:
            sockets[up[1]] = up
    require(set(paths) == set(sockets) == set(PLAYERS), "missing client or gateway path")
    a, b = (paths[p] for p in PLAYERS)
    require(a.groups()[1:4] == b.groups()[1:4] and len({a[2], a[3], a[4], a[5], b[5]}) == 5,
            "wrong C/M/L/N owners")
    require(a[6] != b[6] and a[7] != b[7] and a[8] != b[8], "expected two independent bindings")
    require(a[9] == b[9] and 0 < int(a[9]) <= 65535, "different gateway instances")
    require(len({a[9], sockets["alice"][2], sockets["bob"][2]}) == 3, "socket alias")

    def event(player: str, stage: str, request: int = 0, size: int = 0) -> str:
        p = paths[player]
        thread = p[4] if stage == "handler" else p[5] if stage == "send-accepted" else p[3]
        return (f"{stage} thread={thread} session={p[6]} transport={p[7]} generation={p[8]} "
                f"request={request} bytes={size}")

    # All rows, including unrecognized or contradictory ones, must be consumed.
    cursor = 1
    for frame, commands in enumerate((0, 2, 4, 5), 1):
        clock = 100 * (frame - 1)
        if frame > 1:
            require(rows[cursor:cursor+1] == [f"session clock={clock}ms expired=0 online=2"], "bad session clock")
            cursor += 1
        end = next((i for i in range(cursor, len(rows)) if rows[i].startswith("online ")), len(rows))
        checkpoint = (f"online live=2 retired=0 commands={commands} broadcasts={int(frame == 4)} "
                      "cancelled=0 pending=0 bytes=0 timers=0")
        require(end < len(rows) and rows[end] == checkpoint, "missing live checkpoint")
        batch = rows[cursor:end]
        cursor = end + 1
        reads, expected_reads = Counter(), Counter()
        events = []
        read_positions = {"1": [], "2": []}
        for index, row in enumerate(batch):
            read = READ.fullmatch(row)
            if read:
                reads[read[1]] += int(read[2])
                read_positions[read[1]].append(index)
            else:
                events.append(row)
        quiet = f"cr1 quiet frames={frame} pending=0 bytes=0 timers=0"
        expected = [quiet]
        order = []
        # Request numbers are assigned in actual M arrival order, independently
        # of connection accept order or C's local per-player sequence.
        incoming = [r for r in events if r.startswith("cr1 command ")]
        players = [r.split()[2] for r in incoming if len(r.split()) > 2]
        senders = PLAYERS if frame in (2, 3) else ("alice",) if frame == 4 else ()
        require(Counter(players) == Counter(f"player={p}" for p in senders), "wrong command origins")
        # Interleaving is free between owners. A given owner still processes
        # its own requests in the order in which M assigned their numbers.
        numbers = list(range(commands - len(senders) + 1, commands + 1))
        for stage in ("admitted", "handler", "output"):
            actual = [int(m[1]) for r in events if r.startswith(stage + " ")
                      if (m := re.search(r" request=(\d+) ", r))]
            require(actual == numbers, f"wrong {stage} sequence")
        input_edges = {}
        for player in PLAYERS:
            p, up = paths[player], sockets[player]
            require(int(up[2]) <= 65535 and up[3] == p[9] and up[4] == p[2], "wrong client address or owner")
            transport = p[7]
            if frame == 1:
                payload, reply = f"JOIN {player}", f"JOINED {player}"
            elif frame == 4:
                payload = reply = "CAST alice/1/3"
            else:
                payload = ("PING " if frame == 2 else "ECHO ") + f"{player}/1/{frame-1}"
                reply = "REPLY " + payload
            tag = f"player={player} epoch=1 frame={frame}"
            sent = f"cr1 sent {tag} bytes={len(payload)+4} payload={payload}"
            received = f"cr1 received {tag} bytes={len(reply)+4} payload={reply}"
            resident = event(player, "resident")
            expected.extend((received, resident))
            order.extend(((received, quiet), (quiet, resident)))
            if frame < 4 or player == "alice":
                expected_reads[transport] += len(payload) + 4
                expected.append(sent)
                order.append((sent, received))
            if frame == 1:
                accepted = f"cr1 accepted transport={transport} port={up[2]} thread={p[5]}"
                bound = event(player, "bound")
                send = event(player, "send-accepted", 0, len(reply) + 4)
                expected.extend((up[0], accepted, bound, send))
                input_edges[transport] = ([up[0], accepted], bound)
                order.extend(((up[0], sent), (accepted, bound), (bound, send), (bound, received)))
            elif player in senders:
                request = commands - len(senders) + 1 + players.index(f"player={player}")
                source = (f"cr1 command player={player} transport={transport} request={request} "
                          f"activity={clock} payload={payload}")
                admitted = event(player, "admitted", request, len(payload))
                handler = event(player, "handler", request, len(payload))
                output = event(player, "output", request, len(reply))
                expected.extend((source, admitted, handler, output))
                input_edges[transport] = ([], source)
                order.extend(((source, admitted), (source, handler), (output, received)))
                if frame < 4:
                    send = event(player, "send-accepted", request, len(reply)+4)
                    expected.append(send)
                    order.append((output, send))
                else:
                    for target in PLAYERS:
                        cast = f"broadcast-accepted transport={paths[target][7]} sequence=1 bytes={len(reply)+4}"
                        expected.append(cast)
                        order.append((output, cast))
                        receipt = f"cr1 received player={target} epoch=1 frame=4 bytes={len(reply)+4} payload={reply}"
                        order.extend(((output, receipt), (sent, receipt)))
                        order.append((cast, event(target, "resident")))
        require(reads == expected_reads, f"frame {frame} input bytes")
        require(Counter(events) == Counter(expected), f"frame {frame} event or payload mismatch")
        for transport, (before, after) in input_edges.items():
            indices = read_positions[transport]
            require(all(batch.index(row) < indices[0] for row in before) and indices[-1] < batch.index(after),
                    f"impossible input order at transport {transport}")
        require(all(r.startswith("resident ") for r in events[-2:]), "late event after resident inspection")
        if len(incoming) == 2:
            require(events.index(next(r for r in events if r.startswith("admitted "))) < events.index(incoming[1]),
                    "M must finish admission before handling another command")
        check_command_order(events)
        for first, second in order:
            require(events.index(first) < events.index(second), f"frame {frame} causal order at {second}")
        if frame == 1:
            require(rows[cursor:cursor+2] == [a[0], b[0]], "missing original binding observation")
            cursor += 2

    released = "cr1 released nodes=0 weak=0 timers=0 bytes=0 exceptions=0"
    closed = [released, "cr1 client-exit"]
    for player in PLAYERS:
        closing, down, terminal = (f"cr1 {s} player={player} epoch=1" for s in ("closing", "down", "closed"))
        terminal += " reason=GracefulShutdown"
        closed.extend((closing, down, terminal, event(player, "peer-eof")))
    batch = rows[cursor:cursor+len(closed)]
    require(Counter(batch) == Counter(closed), "client or server close evidence")
    for i in (2, 6):
        first, down, terminal, eof = closed[i:i+4]
        require(batch.index(first) < batch.index(down) < batch.index(terminal) < batch.index(released) and
                batch.index(first) < batch.index(eof), "close order")
    require(batch.index(released) < batch.index("cr1 client-exit"), "C exited before release")
    require(rows[cursor+len(closed):-1] == [
        "online live=0 retired=2 commands=5 broadcasts=1 cancelled=0 pending=0 bytes=0 timers=0",
        "stop admitted live=0 outstanding=0 revokedReply=0",
        "logic accepted=5 handled=5 rejectedStale=0 droppedStale=0",
        "broadcast=1 scheduled=2 accepted=2 offline=0 tasks=0 bytes=0",
        "budget final owners=2 tasks=0 bytes=0",
        "owners=4 peers=2 bound=2 commands=5 unicasts=6 broadcasts=1 cancelled=0 stale=0 Drained remaining=0",
        "drain observers=3 initial=0 forced=0 backlog=0 workerExits=2",
    ], "wrong retirement, stop or drain")


def verify_evidence(directory: Path, mode: str = "CR1", check=verify_client) -> dict:
    result = json.loads((directory / "verified.json").read_text(encoding="utf-8"))
    runs = result["runs"]
    consumer_binary(directory / "inventory.json")
    require(result["mode"] == mode and result["config"] in ("Release", "Debug") and
            result["rounds"] == len(runs) > 0 and len({run["sha256"] for run in runs}) == len(runs) and
            re.fullmatch("[0-9a-f]{64}", result["binary_sha256"]), f"invalid {mode} identity")
    suite = ET.parse(directory / "junit.xml").getroot()
    tests = suite.findall("testcase")
    require(suite.tag == "testsuite" and suite.get("name") == mode and
            len(suite) == len(tests) == len(runs) and suite.get("tests") == str(len(runs)) and
            all(suite.get(k) == "0" for k in ("failures", "errors", "skipped")),
            f"invalid {mode} report")
    normalized = set()
    for number, (test, run) in enumerate(zip(tests, runs), 1):
        trace = directory / f"{number:03}.log"
        text = trace.read_text(encoding="utf-8")
        duration = test.get("time", "")
        require(re.fullmatch(r"\d+\.\d{6}", duration) and 0 < float(duration) < 31, "invalid run time")
        if mode == "CR2":
            # Three one-second listener checks plus one 500 ms retry.
            require(float(duration) >= 3.4, "impossible recovery duration")
        digest = hashlib.sha256(text.rstrip("\n").encode()).digest()
        require(digest not in normalized, "repeated client process")
        normalized.add(digest)
        require(test.get("name") == f"{mode.lower()}.tcp-client.{number:03}" and test.get("status") == "run" and
                [item.tag for item in test] == ["system-out"] and
                test.findtext("system-out") == text and run["sha256"] == file_digest(trace), f"{mode} trace mismatch")
        check(text, run["pid"])
        if mode == "CR5":
            elapsed = re.search(r"cr5 backoff delay_ms=500 elapsed_ms=(\d+)", text)
            require(elapsed and float(duration) >= (550 + int(elapsed[1])) / 1000,
                    "restart skipped backoff or retry horizon")
    return result
