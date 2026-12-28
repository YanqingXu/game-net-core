# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Exercise OL2 rejection paths against the installed consumer's two real rounds."""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from gateway_order_controls import command_controls
from verify_gateway_churn import verify_churn_run, verify_evidence
from verify_gateway_traces import TraceError, require


def verify_controls(directory: Path) -> None:
    summary = verify_evidence(directory, smoke=True)
    require(summary["rounds"] == 2, "need exactly two rounds")
    try:
        verify_evidence(directory)
    except TraceError as error:
        require("profile" in str(error), "wrong smoke rejection")
    else:
        raise TraceError("short run promoted to OL2")
    log = (directory / "churn.log").read_text(encoding="utf-8")
    diagnostics = (directory / "diagnostics.log").read_bytes().splitlines()
    controls = 0

    def reject(bad: str, reason: str, errors: list[bytes] = diagnostics) -> None:
        nonlocal controls
        require(log != bad or errors != diagnostics, f"inactive control for {reason}")
        try:
            verify_churn_run(bad.splitlines(), errors, 2, summary["pid"])
        except TraceError as error:
            require(reason in str(error), f"wrong rejection for {reason}: {error}")
            controls += 1
        else:
            raise TraceError(f"accepted invalid {reason}")

    def change(pattern: str, replacement: str, reason: str) -> None:
        reject(re.sub(pattern, replacement, log, count=1, flags=re.MULTILINE), reason)

    verify_churn_run(command_controls(log, 3, reject), diagnostics, 2, summary["pid"])
    for prefix in ("ol connected=3 ", "peer received CAST 1 peer=2 "):
        rows = log.splitlines()
        marker = next(row for row in rows if row.startswith("ol reclaimed="))
        rows.remove(marker)
        rows.insert(next(i for i, row in enumerate(rows) if row.startswith(prefix)), marker)
        reject("\n".join(rows), "reclamation order")
    change(r"pid=\d+", "pid=0", "process")
    change("starts=1", "starts=2", "single server")
    change("ol round=2", "ol round=1", "restarted")
    change(r"ol connected=3 owner=\d+", "ol connected=3 owner=0", "worker")
    change(r"^bound (.+?) session=\d+ transport=4 ", r"bound \1 session=0 transport=4 ", "changed session")
    change(r"transport=5 generation=\d+", "transport=5 generation=0", "generation")
    change(r"^rebound .+\n", "", "settlement")
    change(r"^(deferred-offline .+)\n", r"\1\n\1\n", "settlement")
    change(r"^(late-offline-ignored .+)\n(survivor .+)\n(late-offline-ignored .+)\n",
           r"\3\n\2\n\1\n", "order")
    change(r"^handler-return-revoked .+\n", "", "settlement")
    change("peer received REPLY c1 peer=5", "peer received REPLY c1 peer=4", "receipt")
    change("peer received REPLY c1", "peer received REPLY HOLD 1", "receipt")
    change(r"^heartbeat .+\n", "", "settlement")
    change("ol pulse=10 ", "ol pulse=9 ", "heartbeat progress")
    change(r"age_ms=\d+", "age_ms=4999", "premature")
    change("idle-close ", "peer-eof ", "settlement")
    change("peer-eof ", "reset ", "settlement")
    change(r"^reset .+\n", "", "settlement")
    change("broadcast-accepted transport=2", "broadcast-accepted transport=3", "settlement")
    change("guestIndexes=0", "guestIndexes=1", "settlement")
    change("witnesses=0", "witnesses=1", "settlement")
    change("timers=2 deferred=0", "timers=1 deferred=0", "settlement")
    change("retired=4 commands=48", "retired=3 commands=48", "checkpoint")
    change("rebounds=4", "rebounds=3", "incomplete round")
    change("droppedStale=2", "droppedStale=1", "drain")
    change("remaining=0", "remaining=1", "drain")
    reject(log, "reset diagnostic", diagnostics[1:])
    reject(log, "extra terminal", diagnostics + [b"unexpected error"])
    reject(log.split("ol finished")[0], "missing")
    reject(log + log, "extra terminal")
    print(f"Rejected {controls} invalid churn samples and smoke promotion.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    verify_controls(parser.parse_args().directory)
