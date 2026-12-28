# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Replay an OL5.1 diagnostic and reject broken page and thread evidence."""

import argparse
from dataclasses import replace
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from verify_gateway_pages import observations, Snapshot, transition, verify
from verify_gateway_traces import require, TraceError


def controls(path, short, bounded):
    report = verify(path, short, bounded)
    ticks = report["ticks"]
    with path.open(encoding="latin1") as source:
        pid = int(next(source).split()[1].split("=")[1])
        blocks = []
        for line in source:
            if line.startswith("pages begin "):
                blocks.append([])
            if line.startswith(("pages ", "ol4 sample=")):
                blocks[-1].append(line)
            if line.startswith("ol4 sample=2 "):
                break
    first, load, quiet = blocks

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
    header = " ".join(first[0].split()[:6])
    reject([header+" 999\n", *first[1:]], "page identity")
    reject([header+" 1 2 3 4 6\n", *first[1:]], "thread lifetime")

    def roster(rows, ids):
        prefix = " ".join(rows[0].split()[:6])
        return [prefix+" "+ids+"\n", *rows[1:]]

    initial = roster(first, "1 2 3 4 5 6")
    reject(initial + roster(load, "1 2 3 4 5") + roster(quiet, "1 2 3 4 5 6"),
           "resurrected thread lifetime")
    reject(initial + roster(load, "1 2 3 4 7 8"), "persistent threads")
    reject([re.sub(r"^pages range \d+", "pages range 4097", line) for line in first],
           "invalid committed range")
    reject([re.sub(r"ms=\d+", "ms=0", line) for line in first+load+quiet], "diagnostic clock")
    reject([*first, *load, *quiet[:-1], re.sub(r"ms=\d+", "ms=0", quiet[-1])],
           "diagnostic clock")
    # Thread churn with a constant count and page churn with a constant
    # total are different from unchanging membership.
    a = Snapshot(0, {1, 2}, {1, 3}, (), 0, 8192, 8192, 0, (1, 1))
    b = replace(a, threads={1, 3}, root={1, 2})
    delta = transition(a, b)
    require(delta["added"] == delta["removed"] == 1 and delta["appeared"] == [3] and
            delta["disappeared"] == [2] and not delta["private_delta"], "lost churn")
    print(f"Replayed {len(report['first_quiet'])} waves, rejected 12 corrupt captures, checked equal-count churn.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("path", type=Path)
    parser.add_argument("--short", action="store_true")
    parser.add_argument("--bounded", action="store_true")
    args = parser.parse_args()
    controls(args.path, args.short, args.bounded)
