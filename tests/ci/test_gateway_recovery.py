# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Adversarial replays of an actual CR2 process. Keep its final line intact."""

from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from test_gateway_client import archive_controls
from verify_gateway_recovery import verify_recovery, verify_recovery_evidence
from verify_gateway_traces import TraceError, require


def controls(text: str, pid: int) -> int:
    verify_recovery(text, pid)
    rows = text.splitlines()
    rejected = 0

    def find(prefix: str) -> int:
        return next(i for i, r in enumerate(rows) if r.startswith(prefix))

    def reject(case: str, changed: list[str]) -> None:
        nonlocal rejected
        require(changed != rows and changed[-1] == rows[-1], f"ineffective mutation {case}")
        try:
            verify_recovery("\n".join(changed), pid)
        except TraceError:
            rejected += 1
            return
        raise AssertionError(f"CR2 accepted {case}")

    # Both upstream connections to the same gateway must coexist.
    bob, alice = [rows[find(f"cr2 accepted transport={t} ")].split(" port=")[1].split()[0] for t in (1, 2)]
    changed = rows.copy()
    for i, r in enumerate(rows):
        if r.startswith("cr2 accepted transport=2 "):
            changed[i] = r.replace(" port=" + alice, " port=" + bob)
        elif r.startswith("cr2 relay epoch=1 "):
            changed[i] = r.replace("upstream=" + alice, "upstream=" + bob)
    reject("simultaneous upstream alias", changed)

    for prefix in ("cr2 failed attempt=1 ", "cr2 backoff ", "cr2 terminal ", "cr2 replacement ",
                   "cr2 stop ", "cr2 silent epoch=3 ", "cr2 silent epoch=4 ", "cr2 connect epoch=3 ",
                   "cr2 partial ", "cr2 lost ", "cr2 closed ", "cr2 offline ", "cr2 listen epoch=1 ",
                   "cr2 up player=alice epoch=2 ", "cr2 received player=bob epoch=1 frame=4 ",
                   "cr2 received player=alice epoch=3 frame=1 ", "cr2 command ", "peer-eof ",
                   "bound ", "handler ", "output ", "send-accepted ", "online live=0 ", "cr2 released "):
        i = find(prefix)
        reject("missing " + prefix, rows[:i] + rows[i+1:])
        reject("duplicate " + prefix, rows[:i] + [rows[i]] + rows[i:])

    for prefix, pattern, replacement in (
        ("cr2 closed player=alice epoch=2 ", "Reset", "PeerEof"),
        ("cr2 closed player=alice epoch=2 ", r"native=\d+", "native=0"),
        ("cr2 partial ", "bytes=2", "bytes=0"),
        ("cr2 relay ", r"upstream=\d+", "upstream=0"),
        ("cr2 accepted ", r"port=\d+", "port=0"),
        ("cr2 up player=alice epoch=3 ", r"server=\d+", "server=0"),
        ("cr2 command player=alice transport=3 ", "alice/2/1", "alice/1/2"),
        ("cr2 received player=alice epoch=3 frame=2 ", "alice/3/", "alice/1/"),
        ("cr2 received player=bob epoch=1 frame=3 ", "bob/1/", "bob/2/"),
        ("resident ", r"generation=\d+", "generation=99"),
        ("handler ", r"thread=\d+", "thread=999999999999999999999"),
        ("cr2 stop ", r"elapsed_ms=\d+", "elapsed_ms=500"),
        ("cr2 silent epoch=3 ", "ms=1000", "ms=1"),
        ("cr2 released ", "timers=0", "timers=1"),
        ("drain observers=", "workerExits=2", "workerExits=1"),
    ):
        changed = rows.copy()
        i = find(prefix)
        changed[i] = re.sub(pattern, replacement, changed[i])
        reject(prefix + replacement, changed)

    for source, target in (
        ("cr2 backoff ", "cr2 failed attempt=1 "),
        ("cr2 listen epoch=1 ", "cr2 failed attempt=1 "),
        ("cr2 terminal ", "cr2 failed attempt=2 "),
        ("cr2 stop ", "cr2 failed attempt=3 "),
        ("cr2 replacement ", "cr2 down player=alice epoch=4"),
        ("cr2 received player=alice epoch=2 frame=2 ", "cr2 sent player=alice epoch=2 frame=2 "),
        ("cr2 sent player=alice epoch=1 frame=2 ", "cr2 received player=alice epoch=1 frame=2 "),
        ("cr2 lost ", "cr2 partial "),
        ("cr2 up player=alice epoch=4 ", "cr2 silent epoch=3 "),
        ("cr2 received player=bob epoch=1 frame=2 ", "cr2 failed attempt=1 "),
        ("read transport=2 ", "cr2 accepted transport=2 "),
        ("output ", "handler "),
    ):
        changed = rows.copy()
        value = changed.pop(find(source))
        changed.insert(changed.index(rows[find(target)]), value)
        reject(source + " before " + target, changed)

    # Segmentation and either legal ordering of admission/handling must survive replay.
    for offset in (0, 1):
        changed = rows.copy()
        changed.remove(rows[find("handler ")])
        changed.insert(changed.index(rows[find("admitted ")]) + offset, rows[find("handler ")])
        i = find("read transport=2 ")
        size = int(rows[i].split("=")[-1])
        if size > 1:
            changed[i:i+1] = ["read transport=2 bytes=1", f"read transport=2 bytes={size-1}"]
        verify_recovery("\n".join(changed), pid)
    # The refusal and the old weak-reference check can happen in either order.
    for epoch in (1, 3):
        changed = rows.copy()
        i, j = find(f"cr2 offline epoch={epoch} "), find(f"cr2 failed attempt={epoch} ")
        changed[i], changed[j] = rows[j], rows[i]
        verify_recovery("\n".join(changed), pid)
    # A scheduler switch immediately after listen() can put the C timer
    # record ahead of the coordinator's log. N cannot accept the new upstream yet.
    listen = rows[find("cr2 listen epoch=1 ")]
    tick = rows[find("cr2 backoff ")]
    changed = rows.copy()
    changed.remove(tick)
    up = rows[find("cr2 up player=alice epoch=2 ")]
    changed.insert(min(changed.index(listen), changed.index(up)), tick)
    verify_recovery("\n".join(changed), pid)
    changed = rows.copy()
    changed.remove(listen)
    changed.insert(changed.index(rows[find("cr2 accepted transport=3 ")]) + 1, listen)
    reject("upstream connected before listener restored", changed)
    return rejected


if __name__ == "__main__":
    directory = Path(sys.argv[1])
    result = verify_recovery_evidence(directory)
    n = controls((directory / "001.log").read_text(encoding="utf-8"), result["runs"][0]["pid"])
    invalid = archive_controls(directory, "CR2", verify_recovery_evidence)
    print(f"CR2 verified {len(result['runs'])} independent runs and rejected {n} invalid recovery traces "
          f"and {invalid} inconsistent archives.")
