#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0
"""Paired native Linux peak-load evidence for the isolated timer candidate."""
import argparse
import csv
import json
import math
import os
from pathlib import Path
import random
import shutil
import statistics
import subprocess
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "installed_acceptance"))
import run_acceptance as evidence
import cpu_attribution as runner

BASELINE = "e391c2f59e1cd0dc9d5cc8a1cbab215b058c488d"
CANDIDATE = "16fa18ca55a58d763b02d571f3232a0bc6a5e53b"
ARMS = ("baseline", "candidate")
CASES = ("paced", "saturated", "control")
PROFILE = {
    "pairs": 8,
    "window_ms": 20000,
    "connections": 128,
    "workers": 2,
    "payload_bytes": 256,
    "timer_period_ns": 1_000_000,
    "cost_budget_pct": 3.0,
    "paced_p99_min_gain_pct": 5.0,
    "bootstrap_resamples": 10000,
}
SCHEMA = "gamenet.linux-timer-peak.v1"
TIMEOUT_MS = 35000
TRACE_CASES = (("baseline", "paced"), ("candidate", "paced"), ("candidate", "control"))


def build(source, work, root, label):
    package, prefix, consumer = (work / f"{label}-{kind}" for kind in ("build", "prefix", "consumer"))
    logs = root / "build" / label
    logs.mkdir(parents=True)

    def run(name, args):
        runner.command_logged(args, logs / f"{name}.log", timeout=600)

    release = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release"]
    run("configure", ["cmake", "-S", source, "-B", package, *release,
                      "-DGAMENET_BUILD_TESTING=OFF", "-DGAMENET_ENABLE_EXPERIMENTAL=OFF",
                      "-DCMAKE_INSTALL_LIBDIR=lib", f"-DCMAKE_INSTALL_PREFIX={prefix}"])
    run("package", ["cmake", "--build", package, "--parallel", "2"])
    run("install", ["cmake", "--install", package])
    run("consumer-configure", ["cmake", "-S", HERE / "peak_consumer", "-B", consumer, *release,
                               f"-DGameNetCore_DIR={prefix}/lib/cmake/GameNetCore"])
    run("consumer-build", ["cmake", "--build", consumer, "--parallel", "2", "--verbose"])
    program = consumer / "gamenet_core_timer_peak"
    shutil.copyfile(package / "CMakeCache.txt", logs / "package-cache.txt")
    shutil.copyfile(consumer / "CMakeCache.txt", logs / "consumer-cache.txt")
    shutil.copyfile(consumer / "installed-core.txt", logs / "installed-core.txt")
    shutil.copyfile(prefix / "lib/libgamenet_core.a", logs / "libgamenet_core.a")
    shutil.copyfile(program, logs / program.name)
    return program


def trial(program, case, destination, cpus, window_ms, trace=False):
    destination.mkdir(parents=True)
    env = dict(os.environ, GAMENET_PEAK_CASE=case, GAMENET_PEAK_WINDOW_MS=str(window_ms),
               GAMENET_PEAK_CPUS=",".join(map(str, cpus)), GAMENET_PEAK_OUTPUT=str(destination))
    cmd = [program, "--scenario", "echo", "--connections", str(PROFILE["connections"]),
           "--threads", str(PROFILE["workers"]), "--payload", str(PROFILE["payload_bytes"]),
           "--timeout-ms", str(TIMEOUT_MS)]
    if trace:
        cmd = ["strace", "-ff", "-qq", "-e", "trace=epoll_wait,epoll_pwait2",
               "-o", destination / "syscall", *cmd]
    with (destination / "echo.json").open("wb") as out, (destination / "stderr.log").open("wb") as err:
        subprocess.run(cmd, check=True, timeout=55, stdout=out, stderr=err, env=env)


def read_sample(path, case, cpus, window_ms):
    info = json.loads((path / "echo.json").read_text(encoding="utf-8"))
    params, echo = info["parameters"], info["measurements"]
    evidence.require(info["status"] == "ok" and info["scenario"] == "echo" and
                     info["platform"] == "linux" and info["backend"] == "epoll" and
                     info["build_type"] == "Release" and
                     params["connections"] == PROFILE["connections"] and
                     params["event_loop_threads"] == PROFILE["workers"] and
                     params["payload_bytes"] == PROFILE["payload_bytes"], "Core echo profile")
    evidence.require(echo["server_stop_outcome"] == "drained" and
                     echo["server_stop_forced_connections"] == 0, "unclean TCP retirement")
    with (path / "peak.csv").open(encoding="ascii", newline="") as stream:
        rows = list(csv.reader(stream))
    meta = dict(rows[1:])
    evidence.require(rows[0] == ["key", "value"] and len(meta) == len(rows) - 1
                     and meta.pop("case") == case, "invalid sample metadata")
    m = {key: int(value) for key, value in meta.items()}
    peers = PROFILE["connections"]
    group_size = peers // 2
    duration = window_ms * 1_000_000
    begin, end = m["window_begin_ns"], m["window_end_ns"]
    cpu_first, cpu_last = m["owner_cpu_begin_ns"], m["owner_cpu_end_ns"]
    sample_error = max(m["owner_cpu_begin_read_end_ns"] - begin,
                       m["owner_cpu_end_read_end_ns"] - end)
    evidence.require(end - begin == duration and begin <= cpu_first <= m["owner_cpu_begin_read_end_ns"]
                     < end <= cpu_last <= m["owner_cpu_end_read_end_ns"]
                     and sample_error <= max(5_000_000, duration // 100), "scoring boundary")
    evidence.require(m["connections"] == m["connected"] == m["disconnected"] == peers
                     and m["payload_bytes"] == PROFILE["payload_bytes"]
                     and m["accept_count_groups"] == 2, "connection accounting")
    counts, clocks, tids = [], [], []
    for worker in range(2):
        count = m[f"scored_echoes_{worker}"]
        cpu = m[f"worker_cpu_end_{worker}"] - m[f"worker_cpu_start_{worker}"]
        evidence.require(m[f"worker_cpu_{worker}"] == cpus[worker] and
                         m[f"peer_cpu_{worker}"] == cpus[worker + 2]
                         and m[f"worker_accepts_{worker}"] == group_size
                         and count > 0 and count % group_size == 0
                         and m[f"warmup_echoes_{worker}"] > 0
                         and 0 < cpu <= m["owner_cpu_end_read_end_ns"] - cpu_first, "worker sample")
        counts.append(count)
        clocks.append(cpu)
        tids.append(m[f"worker_tid_{worker}"])
    evidence.require(len(set(tids)) == 2 and min(tids) > 0, "worker identities")
    completed = sum(counts)
    rate = completed * 1e9 / duration
    evidence.require(echo["round_trips"] == completed
                     and echo["application_bytes"] == 2 * completed * PROFILE["payload_bytes"]
                     and math.isclose(echo["messages_per_second"], rate, rel_tol=1e-9)
                     and math.isclose(echo["elapsed_seconds"], duration / 1e9), "echo accounting")

    period = PROFILE["timer_period_ns"]
    next_due = [begin + period, begin + period]
    last_fired = [0, 0]
    lateness = []
    with (path / "timer.csv").open(encoding="ascii", newline="") as stream:
        rows = csv.reader(stream)
        evidence.require(next(rows) == ["worker", "deadline_ns", "callback_ns"], "timer header")
        for fields in rows:
            worker, due, fired = map(int, fields)
            evidence.require(case != "control" and worker in (0, 1)
                             and due == next_due[worker] < end
                             and fired >= due and fired > last_fired[worker], "timer cadence")
            lateness.append(fired - due)
            last_fired[worker] = fired
            next_due[worker] = due + (1 + (fired - due) // period) * period
    scheduled = 0 if case == "control" else 2 * ((duration - 1) // period)
    evidence.require((not lateness if case == "control" else
                      all(fired > 0 for fired in last_fired) and min(next_due) >= end
                      and len(lateness) <= scheduled), "timer terminal accounting")
    lateness.sort()
    result = {
        "echoes_per_sec": rate,
        "owner_ns_per_echo": sum(clocks) / completed,
        "worker_cpu_pct": [100 * value / (cpu_last - cpu_first) for value in clocks],
        "clock_edge_max_us": sample_error / 1000,
        "missed_ticks": scheduled - len(lateness),
        "scheduled_ticks": scheduled,
        "worker_tids": tids,
    }
    if lateness:
        result.update(timer_p99_us=lateness[math.ceil(0.99 * len(lateness)) - 1] / 1000,
                      timer_p999_us=lateness[math.ceil(0.999 * len(lateness)) - 1] / 1000,
                      timer_max_us=lateness[-1] / 1000)
    return result


def entries():
    for block in range(1, PROFILE["pairs"] + 1):
        offset = (block - 1) % len(CASES)
        for case in CASES[offset:] + CASES[:offset]:
            for label in ARMS if block % 2 else ARMS[::-1]:
                yield block, case, label


def trial_path(root, entry):
    block, case, label = entry
    return root / "trials" / case / f"{block:02d}-{label}"


def paired_delta(before, after, key):
    deltas = [100 * (b[key] / a[key] - 1)
              for a, b in zip(before, after, strict=True)]
    rng = random.Random(4301)
    estimates = sorted(statistics.median(rng.choices(deltas, k=len(deltas)))
                       for _ in range(PROFILE["bootstrap_resamples"]))
    width = len(estimates)
    return {"pairs_pct": deltas, "median_pct": statistics.median(deltas),
            "ci95_pct": [estimates[int(0.025 * width)], estimates[int(0.975 * width)]]}


def summarize(root, cpus):
    expected = {trial_path(root, entry) for entry in entries()}
    evidence.require(expected == {p for p in (root / "trials").glob("*/*") if p.is_dir()},
                     "sample inventory")
    trials = {}
    for entry in entries():
        block, case, label = entry
        trials[(case, label, block)] = read_sample(trial_path(root, entry), case, cpus, PROFILE["window_ms"])
    scores, paired = {}, {}
    for case in CASES:
        arms = {label: [trials[(case, label, i)] for i in range(1, PROFILE["pairs"] + 1)] for label in ARMS}
        keys = ("echoes_per_sec", "owner_ns_per_echo")
        if case != "control":
            keys += ("timer_p99_us", "timer_p999_us")
        paired[case] = {key: paired_delta(arms["baseline"], arms["candidate"], key) for key in keys}
        for label, data in arms.items():
            group = {key: statistics.median(row[key] for row in data) for key in keys}
            group["worker_cpu_pct"] = [statistics.median(row["worker_cpu_pct"][i] for row in data)
                                       for i in range(2)]
            group["clock_edge_max_us"] = max(row["clock_edge_max_us"] for row in data)
            group["missed_ticks"] = sum(row["missed_ticks"] for row in data)
            group["scheduled_ticks"] = sum(row["scheduled_ticks"] for row in data)
            if case != "control":
                group["timer_max_us"] = max(row["timer_max_us"] for row in data)
            scores[f"{case}-{label}"] = group

    benchmark_budget = PROFILE["cost_budget_pct"]
    timer = paired["paced"]["timer_p99_us"]
    throughput = paired["saturated"]["echoes_per_sec"]
    cpu = paired["saturated"]["owner_ns_per_echo"]
    checks = {
        "paced_p99_gain": timer["median_pct"] <= -PROFILE["paced_p99_min_gain_pct"]
                          and timer["ci95_pct"][1] < 0,
        "saturated_throughput_within_budget": throughput["ci95_pct"][0] >= -benchmark_budget,
        "saturated_cpu_within_budget": cpu["ci95_pct"][1] <= benchmark_budget,
        "control_medians_within_budget": all(abs(x["median_pct"]) <= benchmark_budget
                                            for x in paired["control"].values()),
    }
    return {"groups": scores, "paired": paired, "checks": checks,
            "decision": "recommend-review-for-merge" if all(checks.values()) else "hold",
            "trials": [{"case": case, "arm": label, "block": block, **value}
                       for (case, label, block), value in trials.items()]}


def verify_probes(root, cpus):
    for label, case in TRACE_CASES:
        path = root / "syscall-probes" / f"{label}-{case}"
        result = read_sample(path, case, cpus, 1000)
        for tid in result["worker_tids"]:
            lines = (path / f"syscall.{tid}").read_text(encoding="ascii").splitlines()
            precise = any(line.startswith("epoll_pwait2(") for line in lines)
            legacy = any(line.startswith("epoll_wait(") for line in lines)
            evidence.require((precise if (label, case) == ("candidate", "paced")
                              else legacy and not precise), "owner syscall path")


def verify_builds(root):
    for label in ARMS:
        logs = root / "build" / label
        package = evidence.cmake_cache(logs / "package-cache.txt")
        consumer = evidence.cmake_cache(logs / "consumer-cache.txt")
        prefix = package["CMAKE_INSTALL_PREFIX"]
        archive = prefix + "/lib/libgamenet_core.a"
        link = (logs / "consumer-build.log").read_text(encoding="utf-8")
        evidence.require(package["GAMENET_ENABLE_EXPERIMENTAL"] == "OFF"
                         and package["GAMENET_BUILD_TESTING"] == "OFF"
                         and package["CMAKE_BUILD_TYPE"] == consumer["CMAKE_BUILD_TYPE"] == "Release"
                         and package["CMAKE_CXX_COMPILER"] == consumer["CMAKE_CXX_COMPILER"]
                         and consumer["GameNetCore_DIR"] == prefix + "/lib/cmake/GameNetCore"
                         and (logs / "installed-core.txt").read_text().strip() == archive
                         and archive in link and prefix + "/include" in link, "build provenance")


def collect(args, identity):
    root, work = args.output, args.work
    root.mkdir(parents=True)
    work.mkdir(parents=True)
    host = evidence.native_host(root)
    allowed = host["available_cpus"]
    owners = host["pinned_cpus"]
    evidence.require(len(allowed) >= 4 and len({tuple(a) for a in host["cpu_topology"]}) == 2,
                     "two distinct owner cores and two peer CPUs required")
    cpus = owners + [cpu for cpu in allowed if cpu not in owners][:2]
    host["peak_cpus"] = cpus
    evidence.write_json(root / "host.json", host)
    binaries = {label: build(source, work, root, label)
                for label, source in zip(ARMS, (args.baseline, args.candidate), strict=True)}

    for label, case in TRACE_CASES:
        trial(binaries[label], case, root / "syscall-probes" / f"{label}-{case}", cpus, 1000, trace=True)
    verify_probes(root, cpus)
    for entry in entries():
        block, case, label = entry
        print(f"Block {block:02d} {case} {label}", flush=True)
        path = trial_path(root, entry)
        trial(binaries[label], case, path, cpus, PROFILE["window_ms"])
        read_sample(path, case, cpus, PROFILE["window_ms"])
    verify_builds(root)
    evidence.write_json(root / "summary.json", summarize(root, cpus))
    evidence.write_json(root / "manifest.json", dict(schema=SCHEMA, identity=identity, profile=PROFILE,
                                                     files=evidence.file_manifest(root)))


def verify(root, identity):
    manifest = json.loads((root / "manifest.json").read_text())
    evidence.require(manifest["schema"] == SCHEMA and manifest["profile"] == PROFILE
                     and manifest["identity"] == identity, "measurement identity")
    evidence.require(manifest["files"] == evidence.file_manifest(root), "artifact hashes")
    host = json.loads((root / "host.json").read_text())
    evidence.check_native_kernel(host)
    cpus = host["peak_cpus"]
    evidence.require(len(set(cpus)) == 4 and set(cpus) <= set(host["available_cpus"])
                     and cpus[:2] == host["pinned_cpus"], "CPU placement")
    verify_builds(root)
    verify_probes(root, cpus)
    summary = summarize(root, cpus)
    evidence.require(summary == json.loads((root / "summary.json").read_text()), "summary replay")
    print(json.dumps({k: v for k, v in summary.items() if k != "trials"}, indent=2), flush=True)
    if report := os.getenv("GITHUB_STEP_SUMMARY"):
        with Path(report).open("a", encoding="utf-8") as stream:
            stream.write(f"## Paired peak-load decision\n\n**{summary['decision']}**\n\n")
            for key, value in summary["checks"].items():
                stream.write(f"- {key} = {value}\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=lambda p: Path(p).resolve())
    parser.add_argument("--work", type=lambda p: Path(p).resolve())
    parser.add_argument("--baseline", type=lambda p: Path(p).resolve())
    parser.add_argument("--candidate", type=lambda p: Path(p).resolve())
    parser.add_argument("--verify", action="store_true")
    args = parser.parse_args()
    identity = {"baseline": BASELINE, "candidate": CANDIDATE, "observer": evidence.revision(HERE)}
    if args.verify:
        verify(args.output, identity)
        return
    evidence.require(args.work and args.baseline and args.candidate, "both runtime checkouts and build dir required")
    evidence.require(evidence.revision(args.baseline) == BASELINE
                     and evidence.revision(args.candidate) == CANDIDATE
                     and evidence.command("git", "rev-parse", "HEAD^", cwd=args.candidate) == BASELINE,
                     "runtime checkout identity")
    collect(args, identity)


if __name__ == "__main__":
    main()
