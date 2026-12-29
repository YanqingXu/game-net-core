# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Exercise CR4 replay with independent N order and contradictory evidence."""

from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from test_gateway_client import archive_controls
from verify_gateway_burst import verify_burst, verify_burst_evidence
from verify_gateway_traces import TraceError, require


def controls(text: str, pid: int) -> int:
    verify_burst(text, pid)
    rows = text.splitlines()
    rejected = 0

    def index(prefix: str, start: int = 0) -> int:
        return next(i for i in range(start, len(rows)) if rows[i].startswith(prefix))

    def reject(name: str, changed: list[str]) -> None:
        nonlocal rejected
        require(changed != rows and changed[-1] == rows[-1], f"ineffective control {name}")
        try:
            verify_burst("\n".join(changed), pid)
        except TraceError:
            rejected += 1
            return
        raise AssertionError(f"CR4 accepted {name}")

    for prefix in ("cr4 grant ", "cr4 up player=p0 ", "cr4 accepted ", "cr4 login ", "cr4 waiting ",
                   "cr4 pending ", "cr4 release-logins ", "cr4 command ", "admitted ", "handler ", "output ",
                   "send-accepted ", "cr4 received player=alice ", "cr4 received player=bob ", "cr4 reserved ",
                   "QueueFull-close ", "cr4 rejected ", "cr4 down player=excess ", "cr4 closed player=swapB ",
                   "superseded ", "late-offline-ignored ", "cr4 full ", "cr4 resume-logic ", "slow transport=",
                   "ol3 slow=", "high-water ", "tcp closed ", "tcp scopes ", "cr4 reclaimed ", "cr4 released ",
                   "online live=0 ", "logic accepted=", "drain observers="):
        i = index(prefix)
        reject("missing " + prefix, rows[:i] + rows[i+1:])
        reject("duplicate " + prefix, rows[:i] + [rows[i]] + rows[i:])

    for prefix, pattern, replacement in (
        ("cr4 grant ", "members=6", "members=5"),
        ("cr4 grant ", "retry=0", "retry=1"),
        ("cr4 up player=p0 epoch=2 ", "epoch=2", "epoch=1"),
        ("cr4 accepted ", r"port=\d+", "port=0"),
        ("cr4 login ", "status=Created", "status=Rebound"),
        ("cr4 path player=alice ", r"n=\d+", "n=0"),
        ("cr4 waiting ", r"transport=\d+", "transport=1"),
        ("cr4 pending ", "active=9", "active=10"),
        ("cr4 relay ", r"upstream=\d+", "upstream=0"),
        ("cr4 forwarded epoch=1 frame=2 ", "4194308", "4194307"),
        ("cr4 full kind=count", "bytes=32", "bytes=64"),
        ("cr4 full kind=bytes", "depth=2", "depth=4"),
        ("QueueFull-close ", r"request=\d+", "request=0"),
        ("handler ", r"thread=\d+", "thread=0"),
        ("output ", r"generation=\d+", "generation=0"),
        ("send-accepted ", r"transport=\d+", "transport=0"),
        ("late-offline-ignored ", r"generation=\d+", "generation=0"),
        ("cr4 received player=slow epoch=1 frame=2 ", "4194308", "4194307"),
        ("cr4 received player=p0 epoch=2 frame=2 ", "p0", "p1"),
        ("cr4 closed player=swapA epoch=2 ", "PeerEof|Reset", "GracefulShutdown"),
        ("slow transport=", "paused=1", "paused=0"),
        ("slow transport=", r"pending=\d+", "pending=65535"),
        ("tcp loop ", r"peak=\d+", "peak=4202501"),
        ("tcp scopes ", r"global=\d+", "global=16810001"),
        ("tcp closed ", "pending=0", "pending=1"),
        ("cr4 reclaimed ", "weak=0", "weak=1"),
        ("cr4 released ", "timers=0", "timers=1"),
        ("drain observers=", "workerExits=2", "workerExits=1"),
    ):
        changed = rows.copy()
        i = index(prefix)
        changed[i] = re.sub(pattern, replacement, changed[i])
        reject(prefix + replacement, changed)

    for step, early, late in (
        ("1.batch", "cr4 received player=alice ", "cr4 release-logins "),
        ("1.batch", "cr4 received player=bob ", "cr4 release-logins "),
        ("1.batch", "cr4 pending ", "cr4 command "),
        ("1.count", "cr4 received player=alice ", "cr4 resume-logic "),
        ("2.bytes", "cr4 received player=bob ", "cr4 resume-logic "),
        ("1.bytes", "cr4 reserved ", "QueueFull-close "),
        ("2.count", "QueueFull-close ", "cr4 resume-logic "),
        ("2.reuse", "cr4 received player=bob ", "cr4 resume-slow "),
        ("1.quiet", "cr4 received player=alice ", "cr4 reclaimed "),
        ("stop", "cr4 released ", "cr4 client-exit"),
    ):
        start = index("cr4 step=" + step)
        i, j = index(early, start), index(late, start)
        require(i < j, "wrong sample order")
        changed = rows.copy()
        changed[i], changed[j] = rows[j], rows[i]
        reject(early + late, changed)

    for actor, epoch, target in (("excess", 2, "cr4 sent player=excess epoch=2 frame=2 "),
                                 ("swapA", 2, "cr4 connect player=swapB epoch=1 ")):
        block = [r for r in rows if r.startswith(tuple(f"cr4 {stage} player={actor} epoch={epoch}"
                 for stage in ("down", "rejected", "closed")))]
        changed = [r for r in rows if r not in block]
        i = changed.index(rows[index(target)])
        changed[i:i] = block
        reject("close before cause " + actor, changed)

    for src, dest in (("cr4 accepted transport=1 ", "cr4 connect player=alice "),
                      ("cr4 up player=p0 epoch=2 ", "cr4 submitted wave=1 ")):
        changed = rows.copy()
        item = changed.pop(index(src))
        changed.insert(changed.index(rows[index(dest)]), item)
        reject(src + " before " + dest, changed)

    # S may report connection establishment on either side of relay accept.
    for offset in (0, 1):
        changed = rows.copy()
        hop = changed.pop(index("cr4 relay epoch=1 "))
        changed.insert(changed.index(rows[index("cr4 up player=slow epoch=1 ")]) + offset, hop)
        verify_burst("\n".join(changed), pid)
    up = index("cr4 up player=slow epoch=1 ")
    relay = index("cr4 relay epoch=1 ")
    shared = re.search(r"upstream=(\d+)", rows[relay])[1]
    changed = rows.copy()
    changed[relay] = re.sub(r"downstream=\d+", "downstream=" + shared, rows[relay])
    changed[up] = re.sub(r" port=\d+", " port=" + shared, rows[up])
    verify_burst("\n".join(changed), pid)

    # Reorder workers only. Keep each N's local order and all six connect
    # calls ahead of the synthetic accept publications.
    start = index("cr4 step=1.batch")
    end = index("cr4 pending ", start)
    publications = [row for row in rows[start:end] if row.startswith("cr4 accepted ")]
    require(len(publications) == 6, "missing group")
    changed = [row for row in rows if row not in publications]
    i = changed.index(rows[index("cr4 submitted wave=1 ")]) + 1
    worker = publications[0].split(" thread=")[1]
    left = [r for r in publications if r.endswith(" thread=" + worker)]
    right = [r for r in publications if r not in left]
    require(len(left) >= 2 and right, "missing worker publication")
    for sequence in (left + right, right + left):
        verify_burst("\n".join(changed[:i] + sequence + changed[i:]), pid)
    reject("same worker reversed", changed[:i] + left[::-1] + right + changed[i:])
    fragments = []
    for row in rows:
        if row.startswith("read "):
            prefix, size = row.rsplit("=", 1)
            fragments.extend([prefix + "=1"] * int(size))
        else:
            fragments.append(row)
    verify_burst("\n".join(fragments), pid)
    return rejected


if __name__ == "__main__":
    directory = Path(sys.argv[1])
    result = verify_burst_evidence(directory)
    n = controls((directory / "001.log").read_text(encoding="utf-8"), result["runs"][0]["pid"])
    invalid = archive_controls(directory, "CR4", verify_burst_evidence)
    print(f"CR4 verified {len(result['runs'])} independent runs and rejected {n} invalid burst traces "
          f"and {invalid} inconsistent archives.")
