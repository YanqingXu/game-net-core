#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Paired native steady and connection-churn acceptance of the Hub close scan."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import random
import re
import shutil
import statistics
import subprocess
import sys
import xml.etree.ElementTree as ET

import cpu_attribution as cpu
import cpu_variant
import dispatch_budget
import run_acceptance as acceptance

HARNESS = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(HARNESS / "tools"))
import validate_ioe_x10_listener_comparison as listener

SCHEMA = "gamenet.installed-io-uring-hub-close-scan.v1"
BASELINE = "f016487e2b100e76d0c157e295bb7c26f60056ab"
ORIGINAL_HARNESS = "59b580aba39d6fcbc1c81f53763465a75f1eab83"
HUB = "src/experimental/io_uring/IoUringTcpConnectionHub.cc"
HUB_BLOBS = {
    "baseline": "95cf9d4073faccebf63978d8442c47ce1a7abb58",
    "candidate": "fd0be00a8c4076425485e6329d0bda27b32dc412",
}
CHANGED = {
    HUB,
    "tests/contract/io_engine/test_io_uring_tcp_connection_hub.cpp",
    "intents/modules/io_uring_experimental_package.intent.md",
    "docs/migration_status.md",
}
OBSERVER = Path("benchmarks/io_uring/installed_acceptance")
CONSUMER_FILES = ("acceptance.cpp", "CMakeLists.txt")
CHURN_FILES = ("churn-source.cpp", "churn-CMakeLists.txt")
ARMS = ("baseline", "candidate")
PAIRS = {"steady": 12, "churn": 12, "slow-close": 4, "timer": 8}
PROFILE = {
    **acceptance.PROFILE, "steady_rounds": cpu.STEADY_ROUNDS, "timer_rounds": cpu.STEADY_ROUNDS,
    "pairs": PAIRS, "notice_budget": 16, "timer_period_ns": dispatch_budget.TIMER_PERIOD_NS,
    "churn": listener.PARAMETERS,
}
ENV_KEYS = ("GAMENET_TRACE_STEADY", "GAMENET_PROBE_TIMER", "GAMENET_PUMP_NOTICE_BUDGET")


def check_identity(identity, candidate, harness, repeat):
    acceptance.require(
        identity["baseline_revision"] == BASELINE
        and re.fullmatch(r"[0-9a-f]{40}", candidate)
        and re.fullmatch(r"[0-9a-f]{40}", harness)
        and identity["candidate_revision"] == candidate
        and identity["consumer_revision"] == candidate
        and identity["harness_revision"] == harness
        and len({BASELINE, candidate, harness}) == 3
        and identity["repeat"] == repeat,
        "unexpected source, consumer, harness or repeat identity",
    )


def plan(repeat):
    for case, count in PAIRS.items():
        for pair in range(1 if case == "slow-close" else 0, count + 1):
            arms = ARMS if (repeat + pair) % 2 else tuple(reversed(ARMS))
            for arm in arms:
                yield case, pair, arm


def trial_path(root, case, pair, arm):
    return root / "trials" / case / f"{pair:02d}-{arm}"


def paired_interval(deltas, pair_count):
    acceptance.require(len(deltas) == pair_count, "incomplete paired samples")
    rng = random.Random(20261201)
    resampled = sorted(statistics.median(rng.choices(deltas, k=len(deltas))) for _ in range(10000))
    return {
        "paired_median": statistics.median(deltas),
        "bootstrap_95": [resampled[249], resampled[9749]],
        "pair_deltas": deltas,
    }


def contracts(path):
    report = ET.parse(path).getroot()
    cases = list(report.iter("testcase"))
    names = {row.attrib["name"] for row in cases}
    acceptance.require(names == cpu_variant.CONTRACTS and len(cases) == len(names)
                       and not any(list(report.iter(tag)) for tag in ("failure", "error", "skipped")),
                       "not all eleven contracts passed")
    return sorted(names)


def churn_sample(path):
    doc = listener.validate_document(cpu.read_json(path / "metrics.json"),
                                     expected_backend="io_uring")
    m = doc["measurements"]
    elapsed = listener.finite_number(m["workload_wall_seconds"], "churn elapsed time")
    owner = listener.finite_number(m["owner_cpu_ns"], "churn owner CPU")
    waves = m["route_retirement_us"]
    acceptance.require(elapsed > 0 and owner > 0 and isinstance(waves, list)
                       and len(waves) == listener.PARAMETERS["churn_waves"],
                       "missing io_uring churn measurements")
    durations = [listener.finite_number(value, "wave retirement", minimum=0.001)
                 for value in waves]
    byte_count = 2 * m["echo_completions"] * listener.PARAMETERS["payload_bytes"]
    return {
        "owner_ns_per_echo": owner / m["echo_completions"],
        "workload_mib_s": byte_count / (1024 * 1024 * elapsed),
        "echo_mib_s": m["throughput_mib_per_second"],
        "p99_us": m["p99_latency_us"],
        "p999_us": m["p999_latency_us"],
        "slowest_retirement_us": max(durations),
        "slowest_recovery_ms": m["max_capacity_recovery_milliseconds"],
    }


def summarize(root, cpus, repeat):
    rows = []
    paths = set()
    for case, pair, arm in plan(repeat):
        path = trial_path(root, case, pair, arm)
        paths.add(path)
        if case == "churn":
            rows.append(dict(case=case, pair=pair, arm=arm, metrics=churn_sample(path)))
            continue
        scenario = "slow-close" if case == "slow-close" else "steady"
        stats = acceptance.sample(path, "io_uring", scenario, cpus, cpu.STEADY_ROUNDS)
        raw = cpu.raw_metrics(path)
        acceptance.require(raw["native_pump_notice_budget"] == PROFILE["notice_budget"]
                           and raw["native_max_consumer_depth"] == 1
                           and 0 < raw["native_notices_dispatched"]
                           <= raw["native_pump_turns"] * PROFILE["notice_budget"],
                           "dispatch budget or callback depth changed")
        if case == "timer":
            stats.update(dispatch_budget.read_timer(path, raw))
        else:
            acceptance.require(not (path / "timer.csv").exists(), "timer instrumentation in control trial")
        if case == "steady":
            stats["owner_ns_per_echo"] = stats["owner_cpu_ms"] * 1e6 / (
                PROFILE["connections"] * cpu.STEADY_ROUNDS)
        rows.append(dict(case=case, pair=pair, arm=arm, metrics=stats))
    acceptance.require({path for path in (root / "trials").glob("*/*") if path.is_dir()} == paths,
                       "trial inventory changed")
    medians = {}
    for case in PAIRS:
        medians[case] = {}
        for arm in ARMS:
            samples = [row["metrics"] for row in rows
                       if row["case"] == case and row["arm"] == arm and row["pair"] > 0]
            medians[case][arm] = {key: statistics.median(row[key] for row in samples) for key in samples[0]}
            if case == "timer":
                medians[case][arm]["worst_timer_us"] = max(row["timer_max_us"] for row in samples)
                medians[case][arm]["total_missed_ticks"] = sum(row["missed_ticks"] for row in samples)
                medians[case][arm]["total_scheduled_ticks"] = sum(row["scheduled_ticks"] for row in samples)
    effects = {}
    for case, metrics in (
        ("steady", ("owner_ns_per_echo", "throughput_mib_s", "p99_us")),
        ("churn", ("owner_ns_per_echo", "workload_mib_s", "echo_mib_s", "p99_us", "p999_us",
                   "slowest_retirement_us", "slowest_recovery_ms")),
        ("timer", ("timer_p99_us", "timer_max_us", "missed_pct")),
    ):
        effects[case] = {}
        for metric in metrics:
            deltas = []
            for pair in range(1, PAIRS[case] + 1):
                values = {row["arm"]: row["metrics"][metric] for row in rows
                          if row["case"] == case and row["pair"] == pair}
                before, after = values["baseline"], values["candidate"]
                deltas.append(100 * (after / before - 1) if case != "timer" else after - before)
            effects[case][metric] = paired_interval(deltas, PAIRS[case])
    reports = {label: contracts(root / label / "build/contracts.xml")
               for label in (*ARMS, "sanitizers")}
    return dict(medians=medians, effects=effects, trials=rows, contracts=reports)


def source_blob(source):
    return hashlib.sha1(b"blob " + str(len(source)).encode("ascii") + b"\0" + source).hexdigest()


def check_builds(root, prefixes):
    for label in ARMS:
        acceptance.check_build(root / label, prefixes[label])
        inputs = root / label / "inputs"
        actual = source_blob((inputs / "IoUringTcpConnectionHub.cc").read_bytes())
        acceptance.require(actual == HUB_BLOBS[label], f"wrong Hub source blob for {label}")
        cache = acceptance.cmake_cache(inputs / "churn-cache.txt")
        prefix = prefixes[label]
        build = (root / label / "build/churn-build.log").read_text(encoding="utf-8")
        acceptance.require(cache["GameNetCore_DIR"] == f"{prefix}/lib/cmake/GameNetCore"
                           and "-DNDEBUG" in cache["CMAKE_CXX_FLAGS_RELEASE"]
                           and f"{prefix}/include" in build
                           and all(f"{prefix}/lib/{name}" in build for name in acceptance.ARCHIVES)
                           and (inputs / "hub_churn").stat().st_size > 0,
                           "churn consumer is not linked to the expected Release package")
    for filename in ("package-cache.txt", "consumer-cache.txt", "churn-cache.txt"):
        caches = [acceptance.cmake_cache(root / label / "inputs" / filename) for label in ARMS]
        for key in ("CMAKE_CXX_COMPILER", "CMAKE_CXX_FLAGS", "CMAKE_CXX_FLAGS_RELEASE", "CMAKE_BUILD_TYPE"):
            acceptance.require(caches[0][key] == caches[1][key], f"different compiler or flags: {key}")
    for name in (*CONSUMER_FILES, *CHURN_FILES, "libgamenet_core.a"):
        acceptance.require((root / "baseline/inputs" / name).read_bytes()
                           == (root / "candidate/inputs" / name).read_bytes(),
                           f"non-equivalent control: {name}")
    archive = "libgamenet_experimental_io_uring.a"
    acceptance.require((root / "baseline/inputs" / archive).read_bytes()
                       != (root / "candidate/inputs" / archive).read_bytes(),
                       "experimental library did not change")


def build(source, consumer, work, root, label, flags, *, sanitized=False):
    evidence = root / label
    logs = evidence / "build"
    logs.mkdir(parents=True)
    directory, prefix = work / f"{label}-build", work / f"{label}-prefix"

    def logged(name, command):
        cpu.command_logged(command, logs / f"{name}.log", timeout=600)

    config = ["cmake", "-S", source, "-B", directory, "-G", "Ninja",
              "-DGAMENET_ENABLE_EXPERIMENTAL=ON", "-DCMAKE_INSTALL_LIBDIR=lib",
              f"-DCMAKE_INSTALL_PREFIX={prefix}", f"-DCMAKE_CXX_FLAGS={flags}"]
    if sanitized:
        logged("configure", [*config, "-DCMAKE_BUILD_TYPE=Debug", "-DGAMENET_BUILD_TESTING=ON",
                             "-DGAMENET_ENABLE_ASAN_UBSAN=ON"])
    else:
        logged("configure", [*config, "-DCMAKE_BUILD_TYPE=Release", "-DGAMENET_BUILD_TESTING=OFF"])
        logged("package", ["cmake", "--build", directory, "--parallel", "2"])
        logged("install", ["cmake", "--install", directory])
        consumer_build = work / f"{label}-consumer"
        logged("consumer-configure", ["cmake", "-S", consumer, "-B", consumer_build, "-G", "Ninja",
                                      "-DCMAKE_BUILD_TYPE=Release",
                                      f"-DGameNetCore_DIR={prefix}/lib/cmake/GameNetCore"])
        logged("consumer-build", ["cmake", "--build", consumer_build, "--parallel", "2", "--verbose"])
        binary = acceptance.stage_build(evidence, directory, consumer_build, prefix)
        churn_build = work / f"{label}-churn"
        churn_source = HARNESS / OBSERVER / "churn"
        logged("churn-configure", ["cmake", "-S", churn_source, "-B", churn_build, "-G", "Ninja",
                                   "-DCMAKE_BUILD_TYPE=Release",
                                   f"-DGameNetCore_DIR={prefix}/lib/cmake/GameNetCore"])
        logged("churn-build", ["cmake", "--build", churn_build, "--parallel", "2", "--verbose"])
        for name in CONSUMER_FILES:
            shutil.copyfile(source / OBSERVER / name, evidence / "inputs" / name)
        shutil.copyfile(source / HUB, evidence / "inputs/IoUringTcpConnectionHub.cc")
        shutil.copyfile(HARNESS / OBSERVER.parent / "listener_comparison.cpp",
                        evidence / "inputs/churn-source.cpp")
        shutil.copyfile(churn_source / "CMakeLists.txt", evidence / "inputs/churn-CMakeLists.txt")
        shutil.copyfile(churn_build / "CMakeCache.txt", evidence / "inputs/churn-cache.txt")
        churn_binary = churn_build / "hub_churn"
        shutil.copyfile(churn_binary, evidence / "inputs/hub_churn")
        logged("contracts-configure", ["cmake", "-S", source, "-B", directory, "-DGAMENET_BUILD_TESTING=ON"])
    logged("contracts-build", ["cmake", "--build", directory, "--target", "gamenet_io_uring_contracts",
                               "--parallel", "2"])
    env = {**os.environ, "ASAN_OPTIONS": "detect_leaks=1:halt_on_error=1",
           "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1"}
    cpu.command_logged(["ctest", "--test-dir", directory, "--output-on-failure", "--timeout", "30",
                        "--no-tests=error", "--output-junit", logs / "contracts.xml", "-R",
                        r"^contract\.io_engine\.test_(io_uring_|cross_backend_tcp_semantics$)"],
                       logs / "contracts.log", env=env)
    contracts(logs / "contracts.xml")
    if sanitized:
        return None
    archive = "libgamenet_experimental_io_uring.a"
    acceptance.require((directory / "src/experimental/io_uring" / archive).read_bytes()
                       == (prefix / "lib" / archive).read_bytes(),
                       "tested experimental archive differs from installed archive")
    return binary, churn_binary, str(prefix)


def collect(args):
    root, work = args.output.resolve(), args.work.resolve()
    root.mkdir(parents=True)
    work.mkdir(parents=True)
    host = acceptance.native_host(root)
    before, after = args.baseline.resolve(), args.candidate.resolve()
    consumer = after / OBSERVER
    identity = dict(baseline_revision=acceptance.revision(before),
                    candidate_revision=acceptance.revision(after),
                    consumer_revision=acceptance.revision(consumer),
                    harness_revision=acceptance.revision(Path(__file__).resolve().parent),
                    repeat=args.repeat)
    check_identity(identity, args.expected_candidate, args.expected_harness, args.repeat)
    acceptance.require(acceptance.command("git", "show", "-s", "--format=%P", "HEAD", cwd=after) == BASELINE,
                       "candidate is not one commit on the pinned baseline")
    paths = acceptance.command("git", "diff", "--name-only", BASELINE, "HEAD", cwd=after).splitlines()
    acceptance.require(set(paths) == CHANGED, "candidate scope differs from the one-factor experiment")
    (root / "changed-paths.txt").write_text("\n".join(paths) + "\n", encoding="utf-8")
    (root / "hub.diff").write_text(acceptance.command("git", "diff", BASELINE, "HEAD", "--", HUB,
                                                     cwd=after) + "\n", encoding="utf-8")
    flags = f"-ffile-prefix-map={before}=/gamenet-source -ffile-prefix-map={after}=/gamenet-source"
    binaries, churn_binaries, prefixes = {}, {}, {}
    for label, source in zip(ARMS, (before, after)):
        binaries[label], churn_binaries[label], prefixes[label] = build(
            source, consumer, work, root, label, flags)
    check_builds(root, prefixes)
    build(after, consumer, work, root, "sanitizers", flags, sanitized=True)
    acceptance.write_json(root / "host.json", host)
    os.sched_setaffinity(0, host["pinned_cpus"])
    env = {key: value for key, value in os.environ.items() if key not in ENV_KEYS}
    env["GAMENET_PUMP_NOTICE_BUDGET"] = str(PROFILE["notice_budget"])
    for case, pair, arm in plan(args.repeat):
        path = trial_path(root, case, pair, arm)
        if case == "churn":
            path.mkdir(parents=True)
            cpu.command_logged([churn_binaries[arm], "io_uring"], path / "metrics.json",
                               path / "stderr.log", env=env, timeout=60)
            continue
        trial_env = {**env, "GAMENET_PROBE_TIMER": "1"} if case == "timer" else env
        scenario = "slow-close" if case == "slow-close" else "steady"
        rounds = None if case == "slow-close" else cpu.STEADY_ROUNDS
        cpu.trial(binaries[arm], "io_uring", scenario, path, rounds, env=trial_env)
    result = summarize(root, host["pinned_cpus"], args.repeat)
    acceptance.write_json(root / "summary.json", result)
    acceptance.write_json(root / "manifest.json", dict(schema=SCHEMA, **identity, profile=PROFILE,
                          install_prefixes=prefixes, files=acceptance.file_manifest(root)))
    return result


def verify(args):
    root = args.verify_output.resolve()
    manifest = cpu.read_json(root / "manifest.json")
    check_identity(manifest, args.expected_candidate, args.expected_harness, args.repeat)
    acceptance.require(manifest["schema"] == SCHEMA and manifest["profile"] == PROFILE
                       and manifest["files"] == acceptance.file_manifest(root),
                       "evidence profile, inventory or hash mismatch")
    acceptance.require(set((root / "changed-paths.txt").read_text().splitlines()) == CHANGED,
                       "source delta changed")
    host, probe = cpu.read_json(root / "host.json"), cpu.read_json(root / "host-probe.json")
    acceptance.check_native_kernel(probe)
    acceptance.require(all(host[key] == value for key, value in probe.items()), "host mismatch")
    cpus = host["pinned_cpus"]
    acceptance.require(len(cpus) == 2 and cpus == sorted(set(cpus))
                       and set(cpus) <= set(host["available_cpus"])
                       and host["cpu_topology"][0] != host["cpu_topology"][1], "CPU affinity mismatch")
    check_builds(root, manifest["install_prefixes"])
    result = summarize(root, cpus, args.repeat)
    recorded = cpu.read_json(root / "summary.json")
    if args.reanalyze_summary is None:
        acceptance.require(result == recorded, "independent replay mismatch")
        return result

    # The original collector stored one final delta for each metric. Bind the
    # correction to that exact archive and preserve its validation manifest.
    legacy_effects = {
        case: {name: paired_interval(stat["pair_deltas"][-1:], 1)
               for name, stat in metrics.items()}
        for case, metrics in result["effects"].items()
    }
    acceptance.require(args.expected_harness == ORIGINAL_HARNESS
                       and {**result, "effects": legacy_effects} == recorded,
                       "archive does not match the original one-pair summary")
    output = args.reanalyze_summary.resolve()
    acceptance.require(not output.is_relative_to(root), "reanalyzed summary must be outside raw evidence")
    output.parent.mkdir(parents=True, exist_ok=True)
    acceptance.write_json(output, result)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("baseline", "candidate", "work", "output", "verify-output"):
        parser.add_argument(f"--{name}", type=Path)
    parser.add_argument("--expected-candidate", required=True)
    parser.add_argument("--expected-harness", required=True)
    parser.add_argument("--reanalyze-summary", type=Path,
                        help="verify the immutable original archive and write its corrected summary")
    parser.add_argument("--repeat", type=int, choices=(1, 2), required=True)
    args = parser.parse_args()
    if args.verify_output:
        result = verify(args)
        print("Independent replay passed for source, installed archives, contracts, metrics and hashes")
        if args.reanalyze_summary is not None:
            print("Recomputed with 12 steady, 12 churn and 8 timer scored pairs")
    else:
        if not all((args.baseline, args.candidate, args.work, args.output)):
            parser.error("collection requires baseline, candidate, work and output")
        result = collect(args)
    print(json.dumps({key: result[key] for key in ("medians", "effects")}, sort_keys=True))


if __name__ == "__main__":
    try:
        main()
    except (ValueError, KeyError, OSError, subprocess.SubprocessError) as error:
        sys.exit(str(error))
