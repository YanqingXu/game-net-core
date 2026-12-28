# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Mutate the independent consumer's one-cycle OL3 smoke evidence in memory."""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from gateway_order_controls import command_controls
from verify_gateway_pressure import verify_evidence, verify_pressure_run
from verify_gateway_traces import TraceError, require


def verify_controls(directory: Path) -> None:
    summary = verify_evidence(directory, smoke=True)
    require(summary["rounds"] == 1, "need one pressure cycle")
    try:
        verify_evidence(directory)
    except TraceError as error:
        require("profile" in str(error), "wrong smoke rejection")
    else:
        raise TraceError("single pressure cycle counted as OL3")
    path = directory / "pressure.log"
    require(path.stat().st_size <= 512 * 1024, "oversized smoke evidence")
    source = path.read_text(encoding="utf-8")
    controls = 0

    def reject(bad: str, reason: str) -> None:
        nonlocal controls
        require(source != bad, f"inactive control for {reason}")
        try:
            verify_pressure_run(bad.splitlines(), 1, summary["pid"])
        except TraceError as error:
            require(reason in str(error), f"wrong rejection for {reason}: {error}")
            controls += 1
        else:
            raise TraceError(f"accepted invalid {reason}")

    def change(pattern: str, replacement: str, reason: str) -> None:
        reject(re.sub(pattern, replacement, source, count=1, flags=re.MULTILINE), reason)

    verify_pressure_run(command_controls(source, 5, reject), 1, summary["pid"])
    original = source.splitlines()
    marker = next(row for row in original if row.startswith("ol3 reclaimed="))
    for prefix in ("ol connected=3 ", "peer received CAST slow1 peer=2 "):
        rows = original.copy()
        rows.remove(marker)
        rows.insert(next(i for i, row in enumerate(rows) if row.startswith(prefix)), marker)
        reject("\n".join(rows), "reclamation order")
    for prefix in ("peer-eof ", "tcp closed "):
        rows = original.copy()
        late = next(row for row in rows if row.startswith(prefix))
        rows.remove(late)
        rows.insert(rows.index(marker) + 1, late)
        reject("\n".join(rows), "reclamation order")
    change(r"pid=\d+", "pid=0", "process")
    change("starts=1", "starts=2", "server start")
    change("phase=bytes1", "phase=count1", "missing phase")
    change(r"ol connected=3 owner=\d+", "ol connected=3 owner=0", "worker")
    change(r"transport=3 generation=\d+", "transport=3 generation=0", "binding")
    change(r"same=\d other=\d", "same=1 other=1", "owner mapping")
    change(r"^high-water .+\n", "", "snapshots")
    change(r"^tcp loop pending=\d+", "tcp loop pending=9999999", "loop budget")
    change(r" global=\d+ peaks=", " global=99999999 peaks=", "global budget")
    change("paused=0 pending=0", "paused=0 pending=1", "socket recovery")
    change("frame bytes=4194308", "frame bytes=4194307", "order at peer received frame")
    change(r"^(peer received REPLY aslow1 .+)\n", r"\1\n\1\n", "receipt")
    change("REPLY PING slowB1 peer=2", "REPLY PING slowB1 peer=1", "order")
    change("full=count depth=4", "full=count depth=3", "order")
    change("full=bytes depth=2 bytes=64", "full=bytes depth=2 bytes=63", "order")
    change("QueueFull-close ", "admitted ", "order")
    change("REPLY deny peer=6", "REPLY deny peer=5", "order")
    # Preserve both full records but move the resident receipt outside them.
    rows = source.splitlines()
    reply = next(line for line in rows if line.startswith("peer received REPLY PING count1 "))
    rows.remove(reply)
    last = max(i for i, line in enumerate(rows) if line.startswith("ol3 full=count "))
    rows.insert(last + 1, reply)
    reject("\n".join(rows), "order")
    change("OwnerOutstandingByteLimit ", "OwnerOutstandingTaskLimit ", "order")
    change("held=1 tasks=1 bytes=16", "held=1 tasks=2 bytes=16", "order")
    change("held=0 tasks=0 bytes=0", "held=0 tasks=0 bytes=16", "order")
    change(r"^(broadcast-accepted transport=2 .+)\n", r"\1\n\1\n", "settlement")
    change("REPLY PING cast1 ", "REPLY PING cast2 ", "order")
    # Simulate the last JOINED receipt racing ahead of N's send log.
    rows = source.splitlines()
    cohort = next(row for row in rows if row.startswith("ol3 cohort="))
    accepted = next(row for row in rows if row.startswith("send-accepted ") and
                    " transport=17 " in row and row.endswith("request=0 bytes=16"))
    rows.remove(accepted)
    rows.insert(rows.index(cohort)+1, accepted)
    reject("\n".join(rows), "order")
    change(r"age_ms=\d+", "age_ms=4999", "premature expiry")
    change("remaining=6 ready=1", "remaining=6 ready=0", "order")
    change("ol3 expired=2 ", "ol3 expired=3 ", "order")
    change(r"^ol3 pulse=22 .+\n", "", "pulse")
    change("REPLY PING eB1.22 ", "REPLY PING eB1.21 ", "order")
    change(r"^idle-close .+\n", "", "order")
    change("witnesses=0", "witnesses=1", "settlement")
    change("retired=1 commands=7", "retired=1 commands=6", "checkpoint")
    change(r"^ol3 settled=count1 elapsed_ms=\d+", "ol3 settled=count1 elapsed_ms=99999", "stalled")
    change("budget final owners=2 tasks=0", "budget final owners=2 tasks=1", "reservation")
    change("forced=0", "forced=1", "drain")
    reject(source.split("ol3 finished")[0], "missing")
    reject(source + source, "extra pressure terminal")
    print(f"Rejected {controls} invalid pressure samples and smoke promotion.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    verify_controls(parser.parse_args().directory)
