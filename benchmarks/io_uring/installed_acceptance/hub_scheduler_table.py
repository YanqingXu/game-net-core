#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Export scored trials and a post-hoc contrast of the first round of each replacement wave."""

import argparse
import csv
from pathlib import Path
from statistics import median
import struct

import hub_scheduler as probe


def wave_contrast(values):
    """Pair each first round with the median of the other 99 in its own wave."""
    probe.require(len(values) == probe.ROUNDS, "missing rounds")
    first, other = [], []
    for start in range(probe.BLOCK, probe.ROUNDS, probe.BLOCK):
        first.append(values[start])
        other.append(median(values[start + 1:start + probe.BLOCK]))
    return median(first), median(other), median(a - b for a, b in zip(first, other))


def records(root, repeat):
    trials = probe.ref.cpu.read_json(root / "summary.json")["trials"]
    for order, (pair, mode, arm) in enumerate(probe.plan(repeat), 1):
        if pair == 0:
            continue
        path = probe.ref.trial_path(root, mode, pair, arm)
        sample = trials[mode][arm][pair]
        row = dict(repeat=repeat, order=order, pair=pair, mode=mode, arm=arm)
        for key in ("p99_us", "p999_us", "tail_rounds", "tail_echoes", "pre_churn", "after_replacement"):
            row[key] = sample[key]
        rtt = [t for t, in struct.iter_unpack("<Q", (path / "rtt.bin").read_bytes())]
        rank = (99 * probe.LANES - 1) // 100
        p99 = [sorted(rtt[i:i + probe.LANES])[rank] for i in range(0, len(rtt), probe.LANES)]
        row["first_p99_us"], row["later_p99_us"], row["first_extra_p99_us"] = wave_contrast(p99)
        if mode != "control":
            row["no_wait"] = sample["no_wait"]
            row["probe_median_us"] = sample["probe_median_us"]
            groups, _ = probe.windows(path / "schedule.csv", mode)
            for section, rounds in groups.items():
                for metric in rounds[0]:
                    field = section + "_" + metric
                    row[field + "_extra_us"] = sample[field + "_extra_us"]
                    contrast = wave_contrast([item[metric] for item in rounds])
                    row["first_" + field + "_extra_us"] = contrast[-1] / 1000
        yield row


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path, help="parent of repeat-1 and repeat-2")
    parser.add_argument("--expected-harness", required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    rows = []
    for repeat in (1, 2):
        root = args.root / f"repeat-{repeat}"
        probe.verify(root, args.expected_harness, repeat)
        rows.extend(records(root, repeat))
    with args.output.open("w", encoding="utf-8", newline="") as stream:
        keys = list(dict.fromkeys(key for row in rows for key in row))
        writer = csv.DictWriter(stream, fieldnames=keys, lineterminator="\n")
        writer.writeheader()
        for row in rows:
            writer.writerow({k: round(v, 6) if isinstance(v, float) else v for k, v in row.items()})
