#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Collect and replay native, observational per-round scheduler evidence for #47."""

import argparse
from collections import Counter
import csv
import itertools
import os
from pathlib import Path
import shutil
from statistics import mean, median
import struct
import subprocess
import sys

import hub_close_compare as ref
import run_acceptance as acceptance
from run_acceptance import require, write_json


SCHEMA = "gamenet.hub-scheduler.v1"
CANDIDATE = "43dc6d8a78b8751e2b85cea71f8283f95326d0af"
MODES = ("control", "round", "split")
PAIRS = ref.PAIRS["churn"]
PARAMS = ref.listener.PARAMETERS
LANES = PARAMS["active_routes"]
BLOCK = PARAMS["round_trips_per_route_per_wave"]
ROUNDS = BLOCK * (1 + PARAMS["churn_waves"])
HEADER = ("begin_ns,end_ns,owner_cpu_ns,owner_wait_ns,owner_slices,"
          "peer_cpu_ns,peer_wait_ns,peer_slices").split(",")


def plan(repeat):
    orders = list(itertools.permutations(MODES))
    for pair in range(PAIRS + 1):
        arms = ref.ARMS if (pair + repeat) % 2 else ref.ARMS[::-1]
        for mode in orders[(pair + repeat - 1) % len(orders)]:
            for arm in arms:
                yield pair, mode, arm


def check_calibration(rows):
    require(len(rows) == 2 and all(len(row) == 3 and min(row) > 0 for row in rows),
            "scheduler wait unavailable under deliberate contention")


def calibrate(cpu):
    # Establish that wait accounting actually works before interpreting zero.
    program = """
from pathlib import Path
import time
p = Path('/proc/thread-self/schedstat')
read = lambda: list(map(int, p.read_text().split()))
a = read()
until = time.monotonic() + 0.25
while time.monotonic() < until:
    pass
print(*(b - x for b, x in zip(read(), a)))
"""
    children = [subprocess.Popen(["taskset", "-c", str(cpu), sys.executable, "-c", program],
                                 stdout=subprocess.PIPE, text=True) for _ in range(2)]
    rows = [list(map(int, child.communicate(timeout=10)[0].split())) for child in children]
    require(all(child.returncode == 0 for child in children), "calibration failed")
    check_calibration(rows)
    return rows


def tail_rounds(rtt, metrics):
    require(len(rtt) == LANES * ROUNDS, "incomplete RTT vector")
    ordered = sorted(rtt)
    for p, rank in ((50, 500), (99, 990), (999, 999)):
        require(ordered[(rank * len(rtt) - 1) // 1000] == metrics[f"p{p}_latency_us"],
                "recorded RTT distribution differs from benchmark")
    return Counter(i // LANES for i, t in enumerate(rtt) if t >= metrics["p999_latency_us"])


def interval(a, b):
    require(0 < a[0] <= a[1] <= b[0] <= b[1] and
            all(0 <= x <= y for x, y in zip(a[2:], b[2:])), "nonmonotonic snapshot")
    # CPU windows include parts of the probes. A wait can be charged in full
    # after a boundary. Never clip it or infer wait from elapsed minus CPU.
    return dict(wall=b[0] - a[1], owner_cpu=b[2] - a[2], owner_wait=b[3] - a[3],
                peer_cpu=b[5] - a[5], peer_wait=b[6] - a[6])


def matched_rounds(tail, wall):
    # Use a real lower-median non-tail round from the same connection block.
    excluded = set(tail)
    controls = []
    for i in tail:
        base = i // BLOCK * BLOCK
        choices = sorted(set(range(base, base + BLOCK)) - excluded, key=lambda j: (wall[j], j))
        require(choices, "no comparable non-tail round in block")
        controls.append(choices[(len(choices) - 1) // 2])
    return controls


def windows(path, mode):
    stride = 3 if mode == "split" else 2
    with path.open(encoding="ascii", newline="") as stream:
        reader = csv.reader(stream)
        require(next(reader) == HEADER, "unexpected schedule columns")
        rows = [tuple(map(int, row)) for row in reader]
    require(len(rows) == stride * ROUNDS and all(len(row) == len(HEADER) for row in rows),
            "incomplete scheduler trace")
    for a, b in zip(rows, rows[1:]):
        interval(a, b)
    require(all(rows[-1][i] > rows[0][i] for i in (2, 4, 5, 7)), "inactive thread clock")
    groups = {"round": []}
    if mode == "split":
        groups.update(send=[], drain=[])
    for i in range(0, len(rows), stride):
        batch = rows[i:i + stride]
        groups["round"].append(interval(batch[0], batch[-1]))
        if stride == 3:
            groups["send"].append(interval(batch[0], batch[1]))
            groups["drain"].append(interval(batch[1], batch[2]))
    costs = [r[1] - r[0] for r in rows]
    return groups, costs


def analyze(path, mode):
    ref.churn_sample(path)
    m = ref.cpu.read_json(path / "metrics.json")["measurements"]
    data = (path / "rtt.bin").read_bytes()
    require(len(data) == LANES * ROUNDS * 8, "truncated RTT file")
    rtt = [v for v, in struct.iter_unpack("<Q", data)]
    tail = tail_rounds(rtt, m)
    result = dict(p999_us=m["p999_latency_us"], p99_us=m["p99_latency_us"],
                  tail_rounds=len(tail), tail_echoes=sum(tail.values()),
                  pre_churn=sum(n for i, n in tail.items() if i < BLOCK),
                  after_replacement=sum(tail[i] for i in range(BLOCK, ROUNDS, BLOCK)))
    if mode == "control":
        require(not (path / "schedule.csv").exists(), "control contains scheduler calls")
        return result
    groups, costs = windows(path / "schedule.csv", mode)
    rounds = groups["round"]
    require(all(max(rtt[i * LANES:(i + 1) * LANES]) * 1000 <= row["wall"]
                for i, row in enumerate(rounds)), "RTT outside sampled round")
    controls = matched_rounds(tail, [r["wall"] for r in rounds])
    result.update(probe_median_us=median(costs) / 1000, probe_max_us=max(costs) / 1000,
                  no_wait=sum(rounds[i]["owner_wait"] == rounds[i]["peer_wait"] == 0 for i in tail))
    if mode == "split":
        result["tail_midprobe_us"] = mean(costs[i * 3 + 1] for i in tail) / 1000
    for section, rows in groups.items():
        for field in rows[0]:
            label = f"{section}_{field}"
            result[label + "_us"] = mean(rows[i][field] for i in tail) / 1000
            result[label + "_extra_us"] = mean(rows[i][field] - rows[j][field]
                                                for i, j in zip(tail, controls)) / 1000
    return result


def summarize(root, repeat):
    order = list(plan(repeat))
    require(ref.cpu.read_json(root / "order.json") == [list(item) for item in order],
            "trial order drift")
    trials = {mode: {arm: [] for arm in ref.ARMS} for mode in MODES}
    for pair, mode, arm in order:
        path = ref.trial_path(root, mode, pair, arm)
        trials[mode][arm].append(analyze(path, mode))
    medians, effects = {}, {}
    for mode, arms in trials.items():
        medians[mode] = {arm: {k: median(row[k] for row in rows[1:]) for k in rows[0]}
                         for arm, rows in arms.items()}
        effects[mode] = ref.paired_interval(
            [100 * (b["p999_us"] / a["p999_us"] - 1)
             for a, b in zip(arms["baseline"][1:], arms["candidate"][1:])], PAIRS)
    return dict(medians=medians, effects=effects, trials=trials)


def build(source, arm, work, root, flags):
    inputs = root / arm
    inputs.mkdir()
    package, prefix, consumer = (work / f"{arm}-{name}" for name in ("package", "prefix", "consumer"))

    def run(name, *command):
        ref.cpu.command_logged(command, inputs / f"{name}.log", timeout=600)

    run("configure", "cmake", "-S", source, "-B", package, "-G", "Ninja",
        "-DGAMENET_ENABLE_EXPERIMENTAL=ON", "-DGAMENET_BUILD_TESTING=OFF",
        "-DCMAKE_INSTALL_LIBDIR=lib", "-DCMAKE_BUILD_TYPE=Release",
        f"-DCMAKE_INSTALL_PREFIX={prefix}", f"-DCMAKE_CXX_FLAGS={flags}")
    run("package", "cmake", "--build", package, "--parallel", "2")
    run("install", "cmake", "--install", package)
    run("churn-configure", "cmake", "-S", Path(__file__).parent / "churn", "-B", consumer,
        "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DGAMENET_CHURN_SCHEDULER=ON",
        f"-DGameNetCore_DIR={prefix}/lib/cmake/GameNetCore")
    run("churn-build", "cmake", "--build", consumer, "--parallel", "2", "--verbose")
    shutil.copyfile(source / ref.HUB, inputs / "Hub.cc")
    shutil.copyfile(package / "CMakeCache.txt", inputs / "package-cache.txt")
    shutil.copyfile(consumer / "CMakeCache.txt", inputs / "consumer-cache.txt")
    for archive in acceptance.ARCHIVES:
        shutil.copyfile(prefix / "lib" / archive, inputs / archive)
    for binary in ("hub_churn", "hub_schedule"):
        shutil.copyfile(consumer / binary, inputs / binary)
    return consumer


def check_builds(root):
    for arm in ref.ARMS:
        inputs = root / arm
        require(ref.source_blob((inputs / "Hub.cc").read_bytes()) == ref.HUB_BLOBS[arm],
                "wrong Hub source")
        package = acceptance.cmake_cache(inputs / "package-cache.txt")
        consumer = acceptance.cmake_cache(inputs / "consumer-cache.txt")
        prefix = package["CMAKE_INSTALL_PREFIX"]
        build_log = (inputs / "churn-build.log").read_text(encoding="utf-8")
        require(all(package.get(k) == v for k, v in acceptance.CORE_CACHE_KEYS.items())
                and consumer["CMAKE_BUILD_TYPE"] == "Release"
                and consumer["GAMENET_CHURN_SCHEDULER"] == "ON"
                and consumer["GameNetCore_DIR"] == f"{prefix}/lib/cmake/GameNetCore"
                and all(build_log.count(f"{prefix}/lib/{a}") >= 2 for a in acceptance.ARCHIVES)
                and all((inputs / name).stat().st_size > 0 for name in ("hub_churn", "hub_schedule")),
                "installed Release pairing failed")
    core = acceptance.ARCHIVES[0]
    require((root / "baseline" / core).read_bytes() == (root / "candidate" / core).read_bytes(),
            "Core archives differ")


def collect(args):
    work = args.work.resolve()
    root = args.output.resolve()
    root.mkdir(parents=True)
    work.mkdir(parents=True)
    host = acceptance.native_host(root)
    require(sys.byteorder == "little" and host["cpu_topology"][0] != host["cpu_topology"][1],
            "need two distinct cores on little-endian Linux")
    before, after = args.baseline.resolve(), args.candidate.resolve()
    require(acceptance.revision(ref.HARNESS) == args.expected_harness
            and acceptance.revision(before) == ref.BASELINE and acceptance.revision(after) == CANDIDATE,
            "checkout identity mismatch")
    changed = acceptance.command("git", "diff", "--name-only", ref.BASELINE, "HEAD", cwd=after)
    require(set(changed.splitlines()) == ref.CHANGED, "candidate scope drift")
    write_json(root / "host.json", host)
    flags = f"-ffile-prefix-map={before}=/gamenet-source -ffile-prefix-map={after}=/gamenet-source"
    binaries = {arm: build(src, arm, work, root, flags)
                for arm, src in zip(ref.ARMS, (before, after))}
    check_builds(root)
    cpus = host["pinned_cpus"]
    write_json(root / "calibration.json", [calibrate(cpu) for cpu in cpus])
    os.sched_setaffinity(0, cpus)
    order = []
    for pair, mode, arm in plan(args.repeat):
        path = ref.trial_path(root, mode, pair, arm)
        path.mkdir(parents=True)
        env = {k: v for k, v in os.environ.items() if k != "GAMENET_SPLIT_ROUND"}
        if mode == "split":
            env["GAMENET_SPLIT_ROUND"] = "1"
        name = "hub_churn" if mode == "control" else "hub_schedule"
        with (path / "metrics.json").open("wb") as out, (path / "stderr.log").open("wb") as err:
            subprocess.run([binaries[arm] / name, "io_uring"], cwd=path, env=env,
                           stdout=out, stderr=err, timeout=60, check=True)
        order.append([pair, mode, arm])
        print(f"completed {pair:02d} {mode} {arm}", flush=True)
    write_json(root / "order.json", order)
    write_json(root / "summary.json", summarize(root, args.repeat))
    write_json(root / "manifest.json", dict(schema=SCHEMA, harness=args.expected_harness,
               baseline=ref.BASELINE, candidate=CANDIDATE, repeat=args.repeat,
               profile=PARAMS, files=acceptance.file_manifest(root)))


def verify(root, harness, repeat):
    manifest = ref.cpu.read_json(root / "manifest.json")
    require(manifest == dict(schema=SCHEMA, harness=harness, baseline=ref.BASELINE,
                             candidate=CANDIDATE, repeat=repeat, profile=PARAMS,
                             files=acceptance.file_manifest(root)), "identity or checksum mismatch")
    host = ref.cpu.read_json(root / "host.json")
    probe = ref.cpu.read_json(root / "host-probe.json")
    acceptance.check_native_kernel(probe)
    require(all(host[k] == v for k, v in probe.items()) and len(host["pinned_cpus"]) == 2
            and set(host["pinned_cpus"]) <= set(host["available_cpus"])
            and host["cpu_topology"][0] != host["cpu_topology"][1], "CPU or kernel mismatch")
    calibration = ref.cpu.read_json(root / "calibration.json")
    require(len(calibration) == 2, "missing per-core calibration")
    for rows in calibration:
        check_calibration(rows)
    check_builds(root)
    result = summarize(root, repeat)
    require(result == ref.cpu.read_json(root / "summary.json"), "scheduler replay mismatch")
    print(host["cpu_model"], host["kernel"], host["pinned_cpus"])
    for mode in MODES:
        print(mode, result["effects"][mode])
        for arm, values in result["medians"][mode].items():
            print(arm, values)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--baseline", type=Path)
    parser.add_argument("--candidate", type=Path)
    parser.add_argument("--verify-output", type=Path)
    parser.add_argument("--expected-harness", required=True)
    parser.add_argument("--repeat", type=int, choices=(1, 2), required=True)
    options = parser.parse_args()
    if options.verify_output:
        verify(options.verify_output, options.expected_harness, options.repeat)
    else:
        collect(options)
