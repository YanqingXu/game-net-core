# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Replay an OL5.1 diagnostic and reject broken page and thread evidence."""

import argparse
from dataclasses import replace
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from verify_gateway_pages import observations, Snapshot, transition, verify
from verify_gateway_traces import require, TraceError


def controls(path, short, bounded):
    report = verify(path, short, bounded)
    ticks = report["ticks"]
    with path.open(encoding="latin1") as source:
        pid = int(next(source).split()[1].split("=")[1])
        first = []
        for line in source:
            if line.startswith("pages ") or first:
                first.append(line)
            if line.startswith("ol4 sample=0 "):
                break

    def reject(lines, reason):
        try:
            list(observations(iter(lines), pid, 102, ticks, bounded, []))
        except TraceError as e:
            require(reason in str(e), "unexpected rejection")
            return
        raise TraceError("bad page record accepted")

    reject(first[1:], "invalid pages begin")
    reject([first[0].strip()+" "+first[0].split()[-1]+"\n", *first[1:]], "page identity")
    reject(first[:2]+first[1:], "invalid committed range")
    reject(first[:1]+first[2:], "inconsistent private commit")
    reject(first[:-1], "missing or oversized")
    # Thread churn with a constant count and page churn with a constant
    # total are different from unchanging membership.
    a = Snapshot(0, {1, 2}, {1, 3}, (), 0, 8192, 8192, 0, (1, 1))
    b = replace(a, threads={1, 3}, root={1, 2})
    delta = transition(a, b)
    require(delta["added"] == delta["removed"] == 1 and delta["appeared"] == [3] and
            delta["disappeared"] == [2] and not delta["private_delta"], "lost churn")
    print(f"Replayed {len(report['first_quiet'])} waves, rejected 5 corrupt captures, checked equal-count churn.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("path", type=Path)
    parser.add_argument("--short", action="store_true")
    parser.add_argument("--bounded", action="store_true")
    args = parser.parse_args()
    controls(args.path, args.short, args.bounded)
