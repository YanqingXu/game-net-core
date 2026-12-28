# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Negative controls using the installed consumer's three-second OL1 smoke log."""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from gateway_order_controls import command_controls
from verify_gateway_online import verify_evidence, verify_online_run
from verify_gateway_traces import TraceError, require


def verify_controls(directory: Path) -> None:
    summary = verify_evidence(directory, smoke=True)
    require(summary["seconds"] == 3 and summary["windows"] >= 2, "need a multi-window smoke sample")
    try:
        verify_evidence(directory)
    except TraceError as error:
        require("duration profile" in str(error), "wrong smoke rejection")
    else:
        raise TraceError("smoke counted as OL1")

    # Mutate only the bounded smoke sample. Formal logs are always streamed.
    trace = directory / "online.log"
    require(trace.stat().st_size <= 256 * 1024, "oversized smoke log")
    text = trace.read_text(encoding="utf-8")
    pid = summary["pid"]
    controls = 0

    def reject(bad: str, expected: str) -> None:
        nonlocal controls
        require(text != bad, f"missing mutation input: {expected}")
        try:
            verify_online_run(bad.splitlines(), 3, pid)
        except TraceError as error:
            require(expected in str(error), f"wrong rejection for {expected}: {error}")
            controls += 1
        else:
            raise TraceError(f"accepted invalid {expected} evidence")

    verify_online_run(command_controls(text, 1, reject), 3, pid)
    verify_online_run(command_controls(text, 5, reject), 3, pid)  # Broadcast
    reject(text.replace(f"pid={pid}", "pid=0", 1), "process")
    reject(text.replace("ol window=2", "ol window=1", 1), "restarted")
    reject(text.replace("ol window=2", f"ol start pid={pid} seconds=3\nol window=2", 1), "restarted")
    reject(re.sub(r"ol completed=1 elapsed_ms=\d+", "ol completed=1 elapsed_ms=5001", text), "time")
    reject(text.replace("progress=0 batches=0", "progress=1 batches=0", 1), "owners")
    lead, second = text.split("ol window=2\n", 1)

    def change(pattern: str, replacement: str, reason: str) -> None:
        reject(lead + "ol window=2\n" + re.sub(pattern, replacement, second, count=1), reason)

    change(r" n1=\d+", " n1=0", "owner")
    change(r" port=\d+", " port=0", "instance")
    change(r"(resident .+?)generation=\d+", r"\1generation=0", "binding")
    change(r"heartbeat .+\n", "", "event")
    change(r"handler .+\n", "", "event")
    change(r"broadcast-accepted transport=2 .+\n", "", "terminal")
    change(r"peer received REPLY b2 ", "peer received REPLY b1 ", "receipt")
    change(r"peer received CAST 2 peer=2 ", "peer received CAST 2 peer=1 ", "receipt")
    change(r"batches=0", "batches=1", "history")
    change(r"pending=0", "pending=1", "unsettled")
    reject(text.replace("remaining=0", "remaining=1"), "settlement")
    reject(text.split("ol finished")[0], "missing")
    reject(text + text, "extra data")
    print(f"Rejected {controls} invalid online traces and smoke promotion.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    verify_controls(parser.parse_args().directory)
