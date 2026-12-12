#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0
"""Replay both archives for a run, export scored rows, and optionally enforce the split guard."""

import argparse
import csv
import gzip
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys

import ack_pair
import capture
import first_wave as fw


def stack_totals(root):
    """Count exact TCP ACK call chains, not just leaf symbols or packets."""
    ack = re.compile(r"^(?:__)?tcp_send_ack(?:\.|$)")
    pooled = {}
    for run in range(1, fw.PAIRS + 1):
        path = root / f"{run:02}-stacks"
        with (path / "schedule.csv").open(newline="") as stream:
            stamps = list(csv.DictReader(stream))
        windows = [(int(stamps[i * 3]["end_ns"]), int(stamps[i * 3 + 1]["begin_ns"]), i in fw.WAVES)
                   for i in range(100, fw.ROUNDS)]
        # Share exactly the same window and thread assignment as the replay.
        with gzip.open(path / "stacks.gz", "rt", errors="replace") as stream:
            groups = fw.stack_groups(stream, windows, {"ack": re.compile(ack.pattern, re.MULTILINE)})
        for key, counter in groups.items():
            values = pooled.setdefault(key, dict(samples=0, kernel=0, ack=0))
            for field in values:
                values[field] += counter[field]
    return pooled


def write_table(path, rows):
    columns = list(dict.fromkeys(field for row in rows for field in row))
    with path.open("w", encoding="utf-8", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=columns, lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--observer", type=Path, required=True)
    parser.add_argument("--driver", required=True)
    parser.add_argument("--mode", choices=("first-wave", "ack-pair"), required=True)
    parser.add_argument("--run", type=Path, required=True, help="contains repeat-1 and repeat-2")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--require-no-stall", action="store_true")
    args = parser.parse_args()
    if args.require_no_stall and args.mode != "ack-pair":
        parser.error("a split-frame verdict requires ack-pair")
    revision = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=args.observer, text=True)
    fw.require(revision.strip() == capture.OBSERVER, "wrong observer checkout")
    sys.path.insert(0, str(args.observer.resolve() / "benchmarks/io_uring/installed_acceptance"))
    import hub_scheduler as probe
    fw.require(probe.acceptance.revision(args.observer) == capture.OBSERVER, "modified observer")
    module = capture if args.mode == "first-wave" else ack_pair
    trials, hosts, stack_rows = [], [], []
    for repeat in (1, 2):
        args.repeat = repeat
        root = args.run / f"repeat-{repeat}"
        module.verify(args=args, probe=probe, root=root)
        read = probe.ref.cpu.read_json
        summary, host = read(root / "summary.json"), read(root / "host.json")
        digest = hashlib.sha256((root / "manifest.json").read_bytes()).hexdigest()
        run_id = str(host["ci_run_id"])
        fw.require(run_id.isdigit(), "missing workflow run id")
        intro = dict(workflow=run_id, repeat=repeat, cpu=host["cpu_model"])
        entry = dict(**intro, attempt=host["ci_run_attempt"], kernel=host["kernel"],
                     affinity=host["pinned_cpus"], manifest_sha256=digest)
        if module is capture:
            for name, values in sorted(stack_totals(root).items()):
                fw.require(all(summary["samples"][name][k] == values[k] for k in ("kernel", "samples")),
                           "stack counts differ")
                stack_rows.append(dict(**intro, group=name, **values))
        else:
            entry.update(split_guard=summary["split_guard"], paired=summary["paired"],
                         socket_control_us=read(root / "socket-control.json")["medians"])
        hosts.append(entry)
        trials.extend(dict(**intro, **trial) for trial in summary["trials"])
    fw.require(len({(h["workflow"], h["attempt"]) for h in hosts}) == 1, "mixed Actions runs")
    args.output.mkdir(parents=True, exist_ok=True)
    write_table(args.output / f"{args.mode}.csv", trials)
    if stack_rows:
        write_table(args.output / "tcp-ack-stacks.csv", stack_rows)
    verdict = dict(source=capture.BASE, observer=capture.OBSERVER, driver=args.driver, hosts=hosts)
    (args.output / f"{args.mode}.json").write_text(
        json.dumps(verdict, sort_keys=True, indent=2) + "\n", encoding="utf-8", newline="\n")
    print(f"{len(trials)} scored trials from two verified repeats")
    if args.require_no_stall and not all(h["split_guard"] for h in hosts):
        sys.exit("REJECT: first split frame stalled")


if __name__ == "__main__":
    main()
