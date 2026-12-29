# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Challenge CR5 boundaries without mutating the original run."""

from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from test_gateway_client import archive_controls
from verify_gateway_restart import verify_restart, verify_restart_evidence
from verify_gateway_traces import TraceError, require


def controls(text: str, pid: int) -> int:
    rows = text.splitlines()
    verify_restart(text, pid)
    rejected = 0

    def index(prefix: str, start: int = 0) -> int:
        return next(i for i in range(start, len(rows)) if rows[i].startswith(prefix))

    def reject(changed: list[str]) -> None:
        nonlocal rejected
        require(changed != rows and changed[-1] == rows[-1], "ineffective CR5 control")
        try:
            verify_restart("\n".join(changed), pid)
        except TraceError:
            rejected += 1
            return
        raise AssertionError("CR5 accepted inconsistent restart evidence")

    for prefix in ("cr5 listen instance=1", "cr5 up player=work", "cr5 accepted ", "cr5 sent player=pending",
                   "bound ", "admitted ", "handler ", "output ", "send-accepted ", "cr5 waiting ", "cr5 window owner=X",
                   "cr5 stops owner=X", "cr5 revoke ", "cr5 cancelled player=pending", "cr5 lost ",
                   "cr5 sealed owner=X", "cr5 retired owner=X", "cr5 joined owner=X", "cr5 server-down ",
                   "cr5 drain instance=1", "cr5 failed ", "cr5 window owner=Y", "cr5 stops owner=Y",
                   "cr5 sealed owner=Y", "cr5 retired owner=Y", "cr5 joined owner=Y", "cr5 listen instance=2",
                   "cr5 grant ", "cr5 stale ", "cr5 fresh ", "cr5 horizon ", "cr5 received player=alice epoch=2",
                   "cr5 released ", "cr5 drain instance=2", "cr5 independent "):
        i = index(prefix)
        reject(rows[:i] + rows[i+1:])
        reject(rows[:i] + [rows[i]] + rows[i:])

    for prefix, pattern, replacement in (
        ("cr5 listen instance=2", r"port=\d+", "port=0"),
        ("cr5 up player=work", r"port=\d+", "port=0"),
        ("cr5 grant ", "bob=0", "bob=1"),
        ("cr5 stale ", "instance=1", "instance=2"),
        ("cr5 fresh ", "request=1", "request=2"),
        ("cr5 stops owner=Y", "accepted=4", "accepted=3"),
        ("cr5 sealed owner=X", "shutdown=4", "shutdown=3"),
        ("cr5 retired owner=Y", "timer_callbacks=0", "timer_callbacks=1"),
        ("cr5 backoff ", r"elapsed_ms=\d+", "elapsed_ms=500"),
        ("cr5 joined owner=X", "unavailable=4", "unavailable=0"),
        ("cr5 cancelled player=work", "timers=0", "timers=1"),
        ("cr5 drain instance=1", "forced=0", "forced=1"),
        ("cr5 closed player=alice epoch=1", "PeerEof", "GracefulShutdown"),
        ("cr5 received player=alice epoch=2 frame=2", "REPLY", "STALE"),
        ("handler ", r"thread=\d+", "thread=0"),
    ):
        changed = rows.copy()
        i = index(prefix)
        changed[i] = re.sub(pattern, replacement, changed[i])
        reject(changed)

    for first, second in (("cr5 window owner=X", "cr5 stops owner=X"),
                          ("cr5 stops owner=Y", "cr5 sealed owner=Y"),
                          ("cr5 joined owner=Y", "cr5 listen instance=2"),
                          ("cr5 stale ", "cr5 fresh "),
                          ("cr5 fresh ", "cr5 received player=alice epoch=2 frame=2"),
                          ("cr5 horizon ", "cr5 sent player=alice epoch=2 frame=3")):
        i, j = index(first), index(second)
        require(i < j, "unexpected CR5 control order")
        changed = rows.copy()
        changed[i], changed[j] = changed[j], changed[i]
        reject(changed)

    # Exercise the causal edges hidden by otherwise complete line sets.
    second = index("cr5 listen instance=2")
    for source, target, n, start in (
        ("cr5 up player=alice ", "bound ", 2, 0),
        ("send-accepted ", "cr5 fresh ", 1, second),
        ("cr5 sent player=alice epoch=2 frame=2", "cr5 stale ", 1, second),
    ):
        changed = rows.copy()
        i = index(source, start)
        moved = [changed[i]]
        if n == 2:
            moved.append(rows[index("cr5 sent player=alice epoch=1 frame=1")])
        for line in moved:
            changed.remove(line)
        j = changed.index(rows[index(target, start)]) + 1
        reject(changed[:j] + moved + changed[j:])
    for pair in (("alice", "bob"), ("work", "pending")):
        first, last = sorted(pair, key=lambda name: index(f"cr5 down player={name} epoch=1"))
        changed = rows.copy()
        line = changed.pop(index(f"cr5 closed player={first} epoch=1"))
        changed.insert(changed.index(rows[index(f"cr5 down player={last} epoch=1")]) + 1, line)
        reject(changed)

    # Either native retirement order is legal. A second failure must be
    # attributed to Y in the quiescing poll and never before owner quit.
    optional = rows[index("cr5 failed attempt=1 ")].replace("attempt=1", "attempt=2")
    reduced = [row for row in rows if row != optional]
    at = reduced.index(rows[index("cr5 retired owner=Y")])
    verify_restart("\n".join(reduced), pid)
    verify_restart("\n".join(reduced[:at] + [optional] + reduced[at:]), pid)
    reject(reduced[:at-1] + [optional] + reduced[at-1:])
    reject(reduced[:at] + [re.sub(r"thread=\d+", "thread=0", optional)] + reduced[at:])
    fragments = []
    for row in rows:
        if row.startswith("read "):
            prefix, size = row.rsplit("=", 1)
            fragments.extend([prefix + "=1"] * int(size))
        else:
            fragments.append(row)
    verify_restart("\n".join(fragments), pid)
    return rejected


if __name__ == "__main__":
    directory = Path(sys.argv[1])
    result = verify_restart_evidence(directory)
    n = controls((directory / "001.log").read_text(encoding="utf-8"), result["runs"][0]["pid"])
    invalid = archive_controls(directory, "CR5", verify_restart_evidence)
    print(f"CR5 verified {len(result['runs'])} independent runs and rejected {n} invalid restart traces "
          f"and {invalid} inconsistent archives.")
