# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Replay an installed CR3 trace with the original successful ending intact."""

from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from test_gateway_client import archive_controls
from verify_gateway_sessions import verify_diagnostics, verify_sessions, verify_session_evidence
from verify_gateway_traces import TraceError, require


def controls(text: str, pid: int) -> int:
    verify_sessions(text, pid)
    rows = text.splitlines()
    rejected = 0

    def find(prefix: str) -> int:
        return next(i for i, row in enumerate(rows) if row.startswith(prefix))

    def reject(case: str, changed: list[str]) -> None:
        nonlocal rejected
        require(changed != rows and changed[-1] == rows[-1], f"ineffective control {case}")
        try:
            verify_sessions("\n".join(changed), pid)
        except TraceError:
            rejected += 1
            return
        raise AssertionError(f"CR3 accepted {case}")

    for prefix in ("cr3 login role=B ", "cr3 login role=C ", "cr3 login role=R ", "cr3 login role=D ",
                   "cr3 deferred role=A ", "cr3 expired role=B ", "cr3 stale role=C ", "cr3 settled role=R ",
                   "cr3 revoked role=B ", "cr3 stale role=R ", "cr3 guarded ", "cr3 ledger ",
                   "deferred-offline ", "late-offline-ignored ", "handler-return-revoked ", "management-drop ",
                   "owner-drop ", "OfflineSession ", "broadcast-accepted ", "cr3 released ",
                   "cr3 down player=A ", "cr3 received player=bob ", "online live=0 ", "logic accepted="):
        i = find(prefix)
        reject("missing " + prefix, rows[:i] + rows[i+1:])
        reject("duplicate " + prefix, rows[:i] + [rows[i]] + rows[i:])

    for prefix, pattern, replacement in (
        ("cr3 login role=R ", "Existing", "Rebound"),
        ("cr3 login role=D ", "Created", "Existing"),
        ("cr3 login role=C ", "Rebound", "Created"),
        ("cr3 accepted ", r"port=\d+", "port=0"),
        ("cr3 up player=A ", r"thread=\d+", "thread=999999999999999999999"),
        ("cr3 stale role=C ", "login=1", "login=2"),
        ("cr3 stale role=R ", "epoch=1", "epoch=2"),
        ("cr3 closed player=A ", "PeerEof|Reset", "GracefulShutdown"),
        ("cr3 settled role=D ", "seq=3", "seq=2"),
        ("late-offline-ignored ", r"generation=\d+", "generation=5"),
        ("cr3 guarded ", "heartbeat=0", "heartbeat=1"),
        ("session clock=1001", "expired=0", "expired=1"),
        ("cr3 command ", "ECHO A/1", "ECHO C/1"),
        ("handler ", r"thread=\d+", "thread=999999999999999999999"),
        ("output ", r"generation=\d+", "generation=99"),
        ("OfflineSession ", "generation=4", "generation=5"),
        ("owner-drop ", "generation=4", "generation=5"),
        ("cr3 ledger ", "pending=0", "pending=1"),
        ("cr3 released ", "nodes=0", "nodes=1"),
        ("drain observers=", "workerExits=2", "workerExits=1"),
    ):
        changed = rows.copy()
        i = find(prefix)
        changed[i] = re.sub(pattern, replacement, changed[i])
        reject(prefix + replacement, changed)

    for a, b in (("cr3 stale role=B ", "cr3 stale role=A "),
                 ("cr3 settled role=R ", "cr3 stale role=C "),
                 ("cr3 expired role=A ", "cr3 revoked role=A "),
                 ("cr3 login role=R ", "owner-drop "),
                 ("cr3 login role=C ", "handler-return-revoked "),
                 ("cr3 up player=A ", "cr3 received player=A "),
                 ("cr3 released ", "cr3 client-exit"),
                 ("read transport=2 ", "cr3 accepted transport=2 ")):
        changed = rows.copy()
        i, j = find(a), find(b)
        changed[i], changed[j] = rows[j], rows[i]
        reject(f"wrong order of {a} and {b}", changed)

    i, j = [i for i, row in enumerate(rows) if row.startswith("late-offline-ignored ")]
    changed = rows.copy()
    changed[i], changed[j] = rows[j], rows[i]
    reject("offline in forward order", changed)

    i = find("cr3 stale role=C client=C epoch=1 login=1 seq=3 ")
    changed = rows.copy()
    changed[i] = rows[i].replace("epoch=1", "epoch=2")
    reject("same login and sequence on wrong connection", changed)

    # An equal-sized final fragment must not borrow the first fragment's position.
    start, end = find("cr3 step=A"), find("cr3 step=A1")
    changed = rows[:start] + [r for r in rows[start:end] if not r.startswith("read ")] + rows[end:]
    i = next(i for i, row in enumerate(changed) if row.startswith("bound ") and " transport=2 " in row)
    changed[i:i] = ["read transport=2 bytes=7"] * 2
    verify_sessions("\n".join(changed), pid)
    changed[i+1], changed[i+2] = changed[i+2], changed[i+1]
    reject("last equal fragment after binding", changed)
    fragmented = []
    for row in rows:
        if row.startswith("read "):
            prefix, size = row.rsplit("=", 1)
            fragmented.extend([prefix + "=1"] * int(size))
        else:
            fragmented.append(row)
    verify_sessions("\n".join(fragmented), pid)

    # Both peer shutdowns are legal. Never decode native Windows diagnostics as UTF-8.
    reset = re.sub(r"(cr3 closed player=[AB] epoch=1 reason=).*", r"\g<1>Reset native=10054", text)
    verify_sessions(reset, pid)
    diagnostics = [b"TcpConnection error on " + name + b"#1: 10054 \xff" for name in (b"A", b"B")]
    verify_diagnostics(reset, diagnostics)
    for wrong in (diagnostics[::-1], diagnostics[:1], [diagnostics[0].replace(b"10054", b"104"), diagnostics[1]]):
        try:
            verify_diagnostics(reset, wrong)
        except TraceError:
            rejected += 1
        else:
            raise AssertionError("CR3 accepted inconsistent reset diagnostics")

    for source, target, offset in (("cr3 expired role=A ", "cr3 deferred role=A ", 0),
                                   ("cr3 sent player=B ", "cr3 down player=A ", 1)):
        changed = rows.copy()
        row = changed.pop(find(source))
        changed.insert(changed.index(rows[find(target)]) + offset, row)
        reject("impossible C interleaving " + source, changed)

    # M admission and L execution can log in either order.
    for offset in (0, 1):
        changed = rows.copy()
        handler = changed.pop(find("handler "))
        changed.insert(changed.index(rows[find("admitted ")]) + offset, handler)
        verify_sessions("\n".join(changed), pid)
    return rejected


if __name__ == "__main__":
    directory = Path(sys.argv[1])
    result = verify_session_evidence(directory)
    n = controls((directory / "001.log").read_text(encoding="utf-8"), result["runs"][0]["pid"])
    invalid = archive_controls(directory, "CR3", verify_session_evidence)
    print(f"CR3 verified {len(result['runs'])} independent runs and rejected {n} invalid session traces "
          f"and {invalid} inconsistent archives.")
