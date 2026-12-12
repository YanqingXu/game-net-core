#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0
"""Collect or replay pinned pairs. No retry, trimming or pooling across hosts."""
import json
import os
from pathlib import Path
import platform
import random
import shutil
import subprocess
import sys
import time

from paired_stats import analyze, ARMS, PAIRS, SCENARIOS, SESSIONS
from study import CACHE_ARMS, check, read_run, save, sha


def plan():
    rng = random.Random(20261213)
    rows = []
    for s in range(1, SESSIONS + 1):
        for mode in SCENARIOS if s % 2 else SCENARIOS[::-1]:
            starts = [False, True] * (PAIRS // 4)
            rng.shuffle(starts)
            reverse = [bool(s % 2)] + [x for first in starts for x in (first, not first)]
            for pair, flip in enumerate(reverse):
                for slot, arm in enumerate(ARMS[::-1] if flip else ARMS, 1):
                    rows.append(dict(seq=len(rows)+1, session=s, scenario=mode,
                                     pair=pair, slot=slot, arm=arm))
    return rows


def check_schedule(rows, binaries):
    expected = plan()
    check(len(rows) == len(expected), "incomplete paired run")
    last = 0
    for row, item in zip(rows, expected):
        check(all(row[k] == v for k, v in item.items()), item)
        check(row["binary"] == binaries[item["arm"]], item)
        check(last < row["begin_ns"] < row["end_ns"], item)
        last = row["end_ns"]


def check_placement(data, stats, cpus):
    check(len(cpus) == len(set(cpus)) == 4 and min(cpus) >= 0, cpus)
    expected = cpus + [cpus[0]] * 4
    check(data["start_cpu"] == data["end_cpu"] == expected, "thread affinity")
    check(len(data["tids"]) == len(set(data["tids"])) == 8 and min(data["tids"]) > 0,
          "thread identities")
    ports = [p["port"] for p in stats["sockets"]]
    check(data["client_ports"] == ports, "client order")
    check(data["owner_ports"] == ports[::2] + ports[1::2], "I/O mapping")
    if data["scenario"] == "slow":
        check(data["slow_port"] == ports[0], "paused connection")


def topology():
    allowed = sorted(os.sched_getaffinity(0))
    check(len(allowed) >= 4, allowed)
    def read(p):
        return p.read_text().strip() if p.is_file() else None
    cores = []
    for cpu in allowed[:4]:
        folder = Path(f"/sys/devices/system/cpu/cpu{cpu}/topology")
        cores.append(dict(cpu=cpu, package=read(folder/"physical_package_id"),
                          core=read(folder/"core_id"), siblings=read(folder/"thread_siblings_list")))
    return dict(allowed=allowed, selected=cores, cpu_max=read(Path("/sys/fs/cgroup/cpu.max")),
                cpuset=read(Path("/sys/fs/cgroup/cpuset.cpus.effective")))


def path(out, row):
    return out / row["scenario"] / f'{row["seq"]:03}-{row["arm"]}.json'


def run(out, binaries=None):
    if binaries:
        for scenario in SCENARIOS:
            (out/scenario).mkdir()
        for name in ("build.json", "storage.json", "cache.json"):
            shutil.copyfile(binaries/name, out/name)
        (out/"kernel.txt").write_text(platform.release() + "\n")
        (out/"topology.json").write_text(json.dumps(topology(), indent=2) + "\n")
    info = json.loads((out/"topology.json").read_bytes())
    cpus = info["allowed"][:4]
    check(cpus == [c["cpu"] for c in info["selected"]], "CPU selection")
    build = json.loads((out/"build.json").read_bytes())
    check(set(build["binaries"]) == set(ARMS) and build["pinned_source"], "variants")
    storage = json.loads((out/"storage.json").read_bytes())
    check(storage["routes"] == 10000 and storage["peak"] == 64 and
          storage["denied"] == 9936 and storage["end"] == 0, "storage")
    expected = [dict(slots=n, idle=2*n, bytes=2*n*storage["block_bytes"], peak=64, end=0)
                for n in (1, 2)]
    check(json.loads((out/"cache.json").read_bytes()) == expected, "cache ownership")
    journal = out/"schedule.json"
    if binaries:
        schedule = plan()
        for row in schedule:
            if row["pair"] == 0 and row["slot"] == 1:
                print("session", row["session"], row["scenario"], cpus, flush=True)
            exe = binaries / row["arm"]
            row["binary"] = sha(exe)
            check(row["binary"] == build["binaries"][row["arm"]], exe)
            raw = path(out, row)
            with raw.open("xb") as stdout, raw.with_suffix(".stderr").open("xb") as stderr:
                row["begin_ns"] = time.monotonic_ns()
                subprocess.run([exe, row["scenario"]], stdout=stdout, stderr=stderr,
                               timeout=30, check=True)
                row["end_ns"] = time.monotonic_ns()
        check(topology() == info, "CPU topology changed")
        journal.write_text(json.dumps(schedule, indent=2) + "\n")
    rows = json.loads(journal.read_bytes())
    check_schedule(rows, build["binaries"])
    samples = []
    for row in rows:
        raw = path(out, row)
        stats = json.loads(raw.with_suffix(".stderr").read_bytes())
        data = json.loads(raw.read_bytes())
        check_placement(data, stats, cpus)
        result = read_run(raw, row["scenario"], row["arm"], CACHE_ARMS)
        check(row["end_ns"] - row["begin_ns"] >= result["elapsed_us"] * 1000, raw)
        samples.append(dict(**row, **result))
    save(out/"runs.csv", samples)
    analyze(samples, out)
    print(len(rows), "verified process runs, including warmups", flush=True)


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3):
        raise SystemExit("affinity.py OUT [BINARIES]")
    run(*(Path(arg).resolve() for arg in sys.argv[1:]))
