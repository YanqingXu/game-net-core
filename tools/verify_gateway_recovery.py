# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Replay CR2 using the actual client, relay and gateway event streams."""

from __future__ import annotations

from collections import Counter
from pathlib import Path
import re

from verify_gateway_client import verify_evidence
from verify_gateway_online import file_digest
from verify_gateway_traces import require


def verify_recovery(text: str, pid: int) -> None:
    rows = text.splitlines()
    require(pid > 0 and 2 <= len(rows) <= 768 and all(0 < len(r) <= 512 for r in rows), "invalid CR2 size")
    cursor = 0

    def take(expected: str) -> None:
        nonlocal cursor
        require(rows[cursor:cursor+1] == [expected], f"CR2 line {cursor+1}, expected {expected}")
        cursor += 1

    def one(pattern: str) -> re.Match:
        matches = [m for row in rows if (m := re.fullmatch(pattern, row))]
        require(len(matches) == 1, f"CR2 missing or duplicate {pattern}")
        return matches[0]

    take(f"cr2 start pid={pid}")
    ports = one(r"cr2 ports server=(\d+) relay=(\d+)")
    take(ports[0])
    server, relay = ports.groups()
    require(server != relay and all(0 < int(p) <= 65535 for p in (server, relay)), "wrong listener")
    # Sequential login, each after a settled offline. The gateway allocates
    # session, transport and generation starting at one in this fresh process.
    paths = {}
    for row in rows:
        match = re.fullmatch(r"cr2 path player=(alice|bob) c=(\d+) m=(\d+) l=(\d+) n=(\d+) "
                             r"session=(\d+) transport=([1-5]) generation=(\d+) server=(\d+)", row)
        if match:
            paths[int(match[7])] = match
    require(set(paths) == set(range(1, 6)), "incomplete binding history")
    c, m, logic, worker = paths[1].groups()[1:5]
    workers = {worker, paths[2][5]}
    require(len({c, m, logic, *workers}) == 5, "wrong loop topology")
    sockets = {}
    for index, path in sorted(paths.items()):
        player = "bob" if index == 1 else "alice"
        epoch = max(1, index - 1)
        require(path[1] == player and path.groups()[1:4] == (c, m, logic) and path[5] in workers and
                path[6] == path[7] == path[8] and path[9] == server, "wrong gateway binding")
        up = one(fr"cr2 up player={player} epoch={epoch} port=(\d+) server=(\d+) thread={c}")
        accepted = one(fr"cr2 accepted transport={index} port=(\d+) thread={path[5]}")
        require(up[2] == (server if index == 1 else relay) and
                all(0 < int(p) <= 65535 for p in (up[1], accepted[1])), "wrong client endpoint")
        require(up[1] != up[2] and accepted[1] != server, "loopback self-connect")
        if index == 1:
            require(up[1] == accepted[1], "bob must connect directly")
            resident_port = accepted[1]
        else:
            require(accepted[1] != resident_port, "aliased live upstreams")
        sockets[index] = up, accepted

    def event(stage: str, index: int, request: int = 0, size: int = 0) -> str:
        thread = logic if stage == "handler" else paths[index][5] if stage == "send-accepted" else m
        return (f"{stage} thread={thread} session={index} transport={index} generation={index} "
                f"request={request} bytes={size}")

    def exchange(index: int, frame: int, commands: int, retired: int) -> None:
        """Exactly one outstanding request between two OL checkpoints."""
        nonlocal cursor
        player = paths[index][1]
        epoch = max(1, index - 1)
        joining = frame == 1
        lost = index != 1 and frame == 3
        live = 1 if index == 1 or lost else 2
        checkpoint = (f"online live={live} retired={retired} commands={commands} broadcasts=0 "
                      "cancelled=0 pending=0 bytes=0 timers=0")
        end = next((i for i in range(cursor, len(rows)) if rows[i].startswith("online ")), len(rows))
        batch = rows[cursor:end]
        cursor = end
        take(checkpoint)
        residents = [event("resident", 1)]
        if live == 2:
            residents.append(event("resident", index))
        require(batch[-live:] == residents, f"wrong resident at {checkpoint}")
        batch = batch[:-live]
        verb = "PING" if player == "bob" else "ECHO"
        payload = f"JOIN {player}" if joining else f"{verb} {player}/{epoch}/{frame-1}"
        reply = f"JOINED {player}" if joining else "REPLY " + payload
        tx, rx = len(payload) + 4, len(reply) + 4
        tag = f"player={player} epoch={epoch} frame={frame}"
        sent = f"cr2 sent {tag} bytes={tx} payload={payload}"
        received = (f"cr2 partial epoch={epoch} frame=3 bytes=2" if lost else
                    f"cr2 received {tag} bytes={rx} payload={reply}")
        send = event("send-accepted", index, 0 if joining else commands, rx)
        up, accepted = sockets[index]
        expected = [sent, send, received]
        edges = [(sent, received)]
        reads = [(i, r, int(match[1])) for i, r in enumerate(batch)
                 if (match := re.fullmatch(fr"read transport={index} bytes=([1-9]\d*)", r))]
        require(sum(size for _, _, size in reads) == tx, "wrong request length")
        expected.extend(row for _, row, _ in reads)
        if joining:
            source = output = event("bound", index)
            expected.extend((up[0], accepted[0], source))
            edges.append((up[0], sent))
            if index == 3:
                tick = "cr2 backoff epoch=1 drained=1 delay_ms=500"
                restored = f"cr2 listen epoch=1 port={relay}"
                expected.extend((tick, restored))
                edges.extend(((tick, up[0]), (restored, accepted[0])))
        else:
            age = 100 * (frame - 1 if index == 1 else epoch - 1)
            source = (f"cr2 command player={player} transport={index} request={commands} "
                      f"activity={age} payload={payload}")
            admitted = event("admitted", index, commands, len(payload))
            handler = event("handler", index, commands, len(payload))
            output = event("output", index, commands, len(reply))
            expected.extend((source, admitted, handler, output))
            edges.extend(((source, admitted), (source, handler), (admitted, output), (handler, output)))
        # The sender can still be logging after a real receipt on another thread.
        edges.extend(((output, send), (output, received)))
        if index != 1:
            hop = (f"cr2 relay epoch={epoch} frame={frame} downstream={up[1]} upstream={accepted[1]} "
                   f"request={tx} reply={rx} forwarded={2 if lost else rx}")
            expected.append(hop)
            edges.extend(((output, hop), (hop, received)))
        if lost:
            eof = event("peer-eof", index)
            expected.append(eof)
            edges.extend(((received, eof), (send, eof)))
        require(Counter(batch) == Counter(expected), f"unexpected CR2 frame events at {tag}")
        require(reads[-1][0] < batch.index(source), "read after processing")
        if joining:
            require(max(batch.index(accepted[0]), batch.index(up[0])) < reads[0][0], "read before connection")
        elif index != 1:
            # Only ECHO waits for the coordinator's synchronous C post before forwarding.
            require(batch.index(sent) < reads[0][0], "relay read before client send returned")
        for first, second in edges:
            require(batch.index(first) < batch.index(second), f"impossible order at {second}")

    take("cr2 connect epoch=1 player=bob retry=0 call=1")
    exchange(1, 1, 0, 0)
    take("cr2 connect epoch=1 player=alice retry=1 call=1")
    for epoch in range(1, 5):
        commands = (epoch - 1) * 3
        index = epoch + 1
        exchange(index, 1, commands, epoch - 1)
        take(paths[index][0])
        take(paths[1][0])
        exchange(index, 2, commands + 1, epoch - 1)
        if epoch in (2, 3):
            take(f"cr2 policy epoch={epoch} retry={int(epoch == 3)}")
        exchange(index, 3, commands + 2, epoch)
        unavailable = f"cr2 unlistened epoch={epoch} port={relay}"
        silent = f"cr2 silent epoch={epoch} ms=1000 accepted=0"
        listen = f"cr2 listen epoch={epoch} port={relay}"
        failed = f"cr2 failed attempt={epoch} thread={c}"
        offline = f"cr2 offline epoch={epoch} weak=0 pending=0 bytes=0 receipt_timers=0"
        if epoch % 2:
            take(unavailable)
        take(f"cr2 down player=alice epoch={epoch}")
        take(f"cr2 lost player=alice epoch={epoch} frame=3 pending=0 timers=0")
        if epoch % 2:
            take(f"cr2 closed player=alice epoch={epoch} reason=PeerEof native=0")
            # Refusal may arrive before or after the coordinator checks old weak refs.
            require(set(rows[cursor:cursor+2]) == {offline, failed}, "missing failure or original retirement")
            cursor += 2
        else:
            take(one(fr"cr2 closed player=alice epoch={epoch} reason=Reset native=[1-9]\d*")[0])
            if epoch == 4:
                take("cr2 replacement epoch=4 accepted=1 stopped=1")
            take(offline)
        if epoch == 2:
            take(silent)
            take(unavailable)
            take("cr2 connect epoch=3 player=alice retry=0 call=2")
            take(failed)
            take("cr2 terminal epoch=2 reason=ConnectFailed")
        if epoch == 3:
            stop = one(r"cr2 stop epoch=3 cross_thread=1 elapsed_ms=(\d+)")
            require(int(stop[1]) < 500, "missed backoff stop window")
            take(stop[0])
            take(listen)
        take(f"session clock={100 * epoch}ms expired=0 online=1")
        exchange(1, epoch + 1, commands + 3, epoch)
        if epoch != 1:
            take(listen if epoch == 2 else silent)
        if epoch in (2, 3):
            take(f"cr2 connect epoch={epoch+1} player=alice retry={int(epoch == 3)} call={epoch+1}")

    take("cr2 closing player=bob epoch=1")
    tail = rows[cursor:cursor+5]
    eof = event("peer-eof", 1)
    require(eof in tail, "missing resident EOF")
    tail.remove(eof)
    require(tail == ["cr2 down player=bob epoch=1", "cr2 closed player=bob epoch=1 reason=GracefulShutdown",
                     "cr2 released nodes=0 weak=0 timers=0 bytes=0 exceptions=0", "cr2 client-exit"],
            "bad C retirement")
    require(rows[cursor+5:] == [
        "online live=0 retired=5 commands=12 broadcasts=0 cancelled=0 pending=0 bytes=0 timers=0",
        "stop admitted live=0 outstanding=0 revokedReply=0",
        "logic accepted=12 handled=12 rejectedStale=0 droppedStale=0",
        "budget final owners=0 tasks=0 bytes=0",
        "owners=4 peers=5 bound=5 commands=12 unicasts=17 broadcasts=0 cancelled=0 stale=0 Drained remaining=0",
        "drain observers=3 initial=0 forced=0 backlog=0 workerExits=2",
        f"cr2 finished pid={pid}",
    ], "bad final settlement")


def verify_diagnostics(trace: str, lines: list[bytes]) -> None:
    # IOCP can report SO_ERROR=0 after a failed ConnectEx completion.
    # The branch and the terminal callback carry the decision.
    require(len(lines) == 5 and all(re.search(rb"Connector::handle(Error|Write) SO_ERROR = \d+: ", lines[i])
                                    for i in (0, 2, 3)), "missing connection failure diagnostics")
    for pos, epoch in ((1, 2), (4, 4)):
        native = re.search(fr"closed player=alice epoch={epoch} reason=Reset native=(\d+)", trace)[1]
        require(f"TcpConnection error on alice#{epoch}: {native} ".encode() in lines[pos], "wrong reset error")


def verify_recovery_evidence(directory: Path) -> dict:
    result = verify_evidence(directory, "CR2", verify_recovery)
    for number, run in enumerate(result["runs"], 1):
        errors = directory / f"{number:03}.err"
        require(errors.is_file() and file_digest(errors) == run["stderr_sha256"], "changed diagnostics")
        verify_diagnostics(errors.with_suffix(".log").read_text(encoding="utf-8"), errors.read_bytes().splitlines())
    return result
