# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Reconcile CR3's two socket ends, binding history and application ledger."""

from __future__ import annotations

from collections import Counter
from pathlib import Path
import re

from verify_gateway_client import verify_evidence
from verify_gateway_online import file_digest
from verify_gateway_traces import require


class Step:
    """The coordinator fences steps. Within one step enforce only causal edges."""

    def __init__(self, name: str, rows: list[str]):
        self.name = name
        self.rows = rows
        self.expected = []
        self.chains = []

    def add(self, *chain: str) -> str:
        self.expected.extend(chain)
        self.chains.append(chain)
        return chain[-1]

    def order(self, *chain: str) -> None:
        self.chains.append(chain)

    def tail(self, *chain: str) -> None:
        require(self.rows[-len(chain):] == list(chain), f"CR3 {self.name} wrong final observations")
        del self.rows[-len(chain):]

    def reads(self, transport: int, size: int, *, before: tuple[str, ...], after: tuple[str, ...] = ()) -> None:
        # There is one inbound frame per active step. TCP may split it.
        reads = [(i, m) for i, row in enumerate(self.rows)
                 if (m := re.fullmatch(rf"read transport={transport} bytes=([1-9]\d*)", row))]
        require(sum(int(m[1]) for _, m in reads) == size, f"CR3 {self.name} input byte count")
        self.expected.extend(m[0] for _, m in reads)
        require(all(r in self.rows[:reads[0][0]] for r in after) and
                all(r in self.rows[reads[-1][0]+1:] for r in before), f"CR3 {self.name} read order")

    def verify(self) -> None:
        actual, wanted = Counter(self.rows), Counter(self.expected)
        require(actual == wanted, f"CR3 {self.name} missing {wanted-actual}, extra {actual-wanted}")
        for chain in self.chains:
            cursor = 0
            for row in chain:
                require(row in self.rows[cursor:], f"CR3 {self.name} causal order at {row}")
                cursor = self.rows.index(row, cursor) + 1


# Values come from sequential authentication in a fresh process. Neither
# transport nor session changes on the second JOIN over C's live connection.
BINDINGS = {"bob": (1, 1, 1), "A": (2, 2, 2), "B": (2, 3, 3),
            "C": (2, 4, 4), "R": (2, 4, 5), "D": (3, 5, 6)}


def client(role: str) -> str:
    return "C" if role in ("R", "D") else role


def stream(role: str) -> str:
    return f"player={client(role)} epoch={2 if role == 'D' else 1}"


def slot(stage: str, role: str, seq: int, kind: str) -> str:
    return (f"cr3 {stage} role={role} client={client(role)} epoch={2 if role == 'D' else 1} "
            f"login={2 if role == 'R' else 1} seq={seq} kind={kind}")


def verify_sessions(text: str, pid: int) -> None:
    rows = text.splitlines()
    # Includes up to 266 distinct one-byte read observations.
    require(pid > 0 and 2 <= len(rows) <= 576 and all(0 < len(row) <= 512 for row in rows), "invalid CR3 size")
    require(rows[0] == f"cr3 start pid={pid}" and rows[-1] == f"cr3 finished pid={pid}", "wrong CR3 process")
    steps = {}
    for row in rows[1:-1]:
        if row.startswith("cr3 step="):
            name = row.removeprefix("cr3 step=")
            require(name not in steps, "duplicate CR3 step")
            steps[name] = Step(name, [])
        else:
            require(steps, "event before first CR3 step")
            steps[name].rows.append(row)
    require(list(steps) == ("bob A A1 A2 B B1 B2 B3 C release C1 C2 C3 renew cast-old refresh cast-new "
                            "R2 ping1 R3 offline D D3 ping2 stop").split(), "CR3 step order")

    def one(pattern: str) -> re.Match:
        matches = [m for row in rows if (m := re.fullmatch(pattern, row))]
        require(len(matches) == 1, f"missing or duplicate {pattern}")
        return matches[0]

    c, m, l, _, server = one(r"cr3 path player=alice c=(\d+) m=(\d+) l=(\d+) n=(\d+) "
                             r"session=2 transport=2 generation=2 server=(\d+)").groups()
    sockets = {t: one(rf"cr3 accepted transport={t} port=([1-9]\d*) thread=(\d+)") for t in range(1, 6)}
    ports = [s[1] for s in sockets.values()]
    workers = {s[2] for s in sockets.values()}
    require(all(0 < int(p) <= 65535 for p in ports + [server]) and
            server not in ports and ports[0] not in ports[1:] and
            all(a != b for a, b in zip(ports[1:], ports[2:])), "CR3 socket alias")
    require(len(workers) == 2 and len(workers | {c, m, l}) == 5 and
            sockets[1][2] not in (sockets[2][2], sockets[4][2]), "CR3 owner assignment")

    def binding(role: str) -> str:
        sid, transport, generation = BINDINGS[role]
        return f"session={sid} transport={transport} generation={generation}"

    def event(stage: str, role: str, request: int = 0, size: int = 0) -> str:
        owner = m
        if stage in ("handler", "handler-return-revoked"):
            owner = l
        if stage in ("send-accepted", "owner-drop", "OfflineSession"):
            owner = sockets[BINDINGS[role][1]][2]
        return f"{stage} thread={owner} {binding(role)} request={request} bytes={size}"

    def path(role: str) -> str:
        player = "bob" if role == "bob" else "alice"
        n = sockets[BINDINGS[role][1]][2]
        return f"cr3 path player={player} c={c} m={m} l={l} n={n} {binding(role)} server={server}"

    def baseline(live: list[str], retired: int, commands: int, casts: int) -> list[str]:
        return [event("resident", r) for r in live] + [
            f"online live={len(live)} retired={retired} commands={commands} broadcasts={casts} "
            "cancelled=0 pending=0 bytes=0 timers=0"]

    def frame(direction: str, role: str, number: int, body: str) -> str:
        return f"cr3 {direction} {stream(role)} frame={number} bytes={len(body)+4} payload={body}"

    for role, status, old in (("bob", "Created", ""), ("A", "Created", ""), ("B", "Rebound", "A"),
                              ("C", "Rebound", "B"), ("D", "Created", "")):
        block = steps[role]
        t = BINDINGS[role][1]
        player = "bob" if role == "bob" else "alice"
        socket = sockets[t]
        up = f"cr3 up {stream(role)} port={socket[1]} server={server} thread={c}"
        receipt = frame("received", role, 1, "JOINED " + player)
        sent = frame("sent", role, 1, "JOIN " + player)
        block.add(up, sent, receipt)
        block.add(socket[0])
        bound = block.add(event("bound", role))
        before = (bound, f"cr3 down {stream(old)}") if old else (bound,)
        block.reads(t, len(player)+9, before=before, after=(socket[0], up))
        login = f"cr3 login role={role} status={status} transport={t}"
        block.add(login, event("send-accepted", role, 0, len(player)+11))
        block.order(bound, login, receipt)
        if old:
            retired = block.add(event("superseded", old), event("deferred-offline", old))
            block.order(bound, event("superseded", old), login, retired)
            closed = one(rf"cr3 closed {stream(old)} reason=(?:PeerEof native=0|Reset native=(?:103|104|10053|10054))")
            block.add(f"cr3 down {stream(old)}", closed[0])
            block.order(sent, f"cr3 down {stream(old)}")
            block.tail(path(role), path("bob"))
        elif role == "bob":
            block.tail(*baseline(["bob"], 0, 0, 0))
        else:
            block.tail(*baseline(["bob", role], 3 if role == "D" else 0, 13 if role == "D" else 0,
                                 2 if role == "D" else 0), path(role), path("bob"))

    # Request number, step, source, client send/receive index and body.
    commands = [
        ("A1", "A", 2, 2, "ECHO A/1"), ("A2", "A", 3, 0, "ECHO A/2"),
        ("B1", "B", 2, 2, "ECHO B/1"), ("B2", "B", 3, 0, "HOLD B/2"), ("B3", "B", 4, 0, "ECHO B/3"),
        ("C1", "C", 2, 2, "ECHO C/1"), ("C2", "C", 3, 3, "ECHO C/2"), ("C3", "C", 4, 0, "ECHO C/3"),
        ("cast-old", "bob", 2, 2, "CAST old"), ("cast-new", "bob", 3, 3, "CAST new"),
        ("R2", "R", 6, 6, "ECHO R/2"), ("ping1", "bob", 4, 4, "PING bob/1"),
        ("R3", "R", 7, 7, "ECHO R/3"), ("D3", "D", 2, 2, "ECHO D/3"), ("ping2", "bob", 5, 5, "PING bob/2")]
    for req, (name, role, sent, received, body) in enumerate(commands, 1):
        block = steps[name]
        t = BINDINGS[role][1]
        player = "bob" if role == "bob" else "alice"
        tick = 0 if req <= 9 else 600 if req == 10 else 1001
        sent_row = block.add(frame("sent", role, sent, body))
        command = block.add(f"cr3 command player={player} transport={t} request={req} activity={tick} payload={body}")
        block.reads(t, len(body)+4, before=(command,))
        admitted = block.add(event("admitted", role, req, len(body)))
        block.order(command, admitted)
        if req == 5:
            continue  # discarded from L's queue
        handler = block.add(event("handler", role, req, len(body)))
        block.order(command, handler)
        if req == 4:
            continue  # revoked while running on L
        cast = body.startswith("CAST")
        reply = body if cast else "REPLY " + body
        output = block.add(event("output", role, req, len(reply)))
        block.order(admitted, output)
        block.order(handler, output)
        expired = None
        if req in (1, 3, 7, 8, 13):
            expired = block.add(slot("expired", role, int(name[1]), "timeout"))
            block.order(sent_row, expired)
        if not received:
            continue  # held on M, later rejected on M or N
        targets = [(role, received)] + ([("R", 5)] if req == 10 else [])
        for target, index in targets:
            dest = BINDINGS[target][1]
            if cast:
                ack = block.add(f"broadcast-accepted transport={dest} sequence={index-1 if dest == 1 else 1} bytes=12")
            else:
                ack = block.add(event("send-accepted", target, req, len(reply)+4))
            receipt = block.add(frame("received", target, index, reply))
            block.order(output, ack)
            block.order(output, receipt)
            block.order(sent_row, receipt)
            if player == "alice":
                deferred = block.add(slot("deferred", role, int(name[1]), "reply"))
                block.order(receipt, deferred)
                if expired:
                    require(receipt in block.rows and deferred in block.rows and
                            expired not in block.rows[block.rows.index(receipt):block.rows.index(deferred)],
                            "timer reentered client receive")

    for name, role, seqs in (("A2", "A", (1, 2)), ("B3", "B", (1, 2, 3)), ("cast-old", "C", (2, 3))):
        steps[name].tail(*(["session clock=600ms expired=0 online=2"] if role == "C" else []),
                         *(slot("revoked", role, seq, "superseded") for seq in seqs))
    steps["release"].tail(event("handler-return-revoked", "B", 4, 8), "cr3 logic skipped=5 revoked=4 dropped=2",
                          event("management-drop", "A", 2, 14))
    late = []
    for r in ("B", "A"):
        late.extend((event("late-offline-ignored", r), event("survivor", "C")))
    for role, seq, old in (("C", 1, "BA"), ("R", 2, "C"), ("D", 3, "RC")):
        replay = []
        for r in old:
            replay.append(slot("stale", r, seq, "timeout"))
            if (r, seq) != ("C", 3):
                replay.append(slot("stale", r, seq, "reply"))
        replay.append(slot("settled", role, seq, "reply"))
        if role == "C":
            replay = late + replay + baseline(["bob", "C"], 2, 6, 0)
        if role == "D":
            replay.append("cr3 ledger accepted=11 matched=3 superseded=7 offline=1 stale=9 pending=0 captures=0")
        steps[f"{role}{seq}"].tail(*replay)

    renew = steps["renew"]
    renew.reads(4, 14, before=(event("refresh-pending", "C"),))
    renew.add(frame("sent", "C", 5, "JOIN alice"))
    renew.add(event("refresh-pending", "C"), event("reply-queued", "C", 8, 14))
    refresh = steps["refresh"]
    reserved = next((r for r in refresh.rows if re.fullmatch(r"reserved owner=[1-9]\d* tasks=1 bytes=12", r)), None)
    require(reserved is not None, "missing N reservation")
    refresh.tail(*baseline(["bob", "R"], 2, 9, 1), path("R"), path("bob"))
    # Old reply and CAST are queued before the second JOINED. Independent
    # metric posts and C receipt can race the final N send observation.
    drop = refresh.add(reserved, event("refreshed", "R"), "cr3 login role=R status=Existing transport=4",
                       "cr3 guarded generation=4 heartbeat=0 offline=0 activity=600", reserved,
                       event("owner-drop", "C", 8, 18))
    for row in (event("OfflineSession", "C", 1, 12), event("send-accepted", "R", 0, 16),
                frame("received", "R", 4, "JOINED alice")):
        refresh.order(drop, refresh.add(row))
    steps["cast-new"].tail(*baseline(["bob", "R"], 2, 10, 2), "session clock=1001ms expired=0 online=2")
    steps["ping1"].tail(*baseline(["bob", "R"], 2, 12, 2))
    steps["ping2"].tail(*baseline(["bob", "D"], 3, 15, 2))

    stop = steps["stop"]
    release = "cr3 released nodes=0 weak=0 timers=0 bytes=0 exceptions=0"
    stop.add(release, "cr3 client-exit")
    for role in ("R", "D", "bob"):
        block = steps["offline"] if role == "R" else stop
        closing, down, closed = (f"cr3 {stage} {stream(role)}" for stage in ("closing", "down", "closed"))
        terminal = block.add(closing, down, closed + " reason=GracefulShutdown")
        block.order(closing, block.add(event("peer-eof", role)))
        if role == "R":
            block.order(terminal, block.add(slot("revoked", "R", 3, "offline")))
            block.tail(*baseline(["bob"], 3, 13, 2))
        else:
            block.order(terminal, release)
    stop.tail(*baseline([], 5, 15, 2), "stop admitted live=0 outstanding=0 revokedReply=0",
              "logic accepted=15 handled=14 rejectedStale=0 droppedStale=2",
              "broadcast=1 scheduled=2 accepted=1 offline=1 tasks=0 bytes=0",
              "broadcast=2 scheduled=2 accepted=2 offline=0 tasks=0 bytes=0",
              "budget final owners=2 tasks=0 bytes=0",
              "owners=4 peers=5 bound=5 commands=15 unicasts=15 broadcasts=2 cancelled=0 stale=0 Drained remaining=0",
              "drain observers=3 initial=0 forced=0 backlog=0 workerExits=2")
    for block in steps.values():
        block.verify()


def verify_diagnostics(text: str, lines: list[bytes]) -> None:
    resets = re.findall(r"cr3 closed player=([AB]) epoch=1 reason=Reset native=(\d+)", text)
    require(len(lines) == len(resets), "wrong number of reset diagnostics")
    for line, (actor, native) in zip(lines, resets):
        require(f"TcpConnection error on {actor}#1: {native} ".encode() in line, "wrong takeover reset")


def verify_session_evidence(directory: Path) -> dict:
    result = verify_evidence(directory, "CR3", verify_sessions)
    for number, run in enumerate(result["runs"], 1):
        errors = directory / f"{number:03}.err"
        require(errors.is_file() and file_digest(errors) == run.get("stderr_sha256"), "changed diagnostics")
        verify_diagnostics(errors.with_suffix(".log").read_text(encoding="utf-8"), errors.read_bytes().splitlines())
    return result
