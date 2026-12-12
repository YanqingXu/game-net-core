#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Compare same-host Release packages differing only in callback Send flushing."""

from __future__ import annotations

import argparse
import json
import os
import re
import statistics
import subprocess
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

import cpu_attribution as profiling
import run_acceptance as acceptance


SCHEMA = "gamenet.installed-io-uring-callback-send-coalescing.v1"
PATCH = "callback-send-coalescing.patch"
CHANGED_SOURCE = "src/experimental/io_uring/IoUringEventLoopPump.cc"
ARMS = {
    "epoll": "epoll",
    "io_uring_immediate": "io_uring",
    "io_uring_coalesced": "io_uring",
}
SLOW_PAIRS = 5
ECHOES = acceptance.PROFILE["connections"] * profiling.STEADY_ROUNDS
CONTRACTS = frozenset(f"contract.io_engine.test_{name}" for name in (
    "cross_backend_tcp_semantics", "io_uring_completion_engine", "io_uring_event_loop_pump",
    "io_uring_tcp_connection_driver", "io_uring_tcp_connection_hub",
    "io_uring_tcp_connection_hub_capacity", "io_uring_tcp_listener",
    "io_uring_tcp_connection_adapter", "io_uring_tcp_server",
    "io_uring_tcp_multi_owner_server", "io_uring_tcp_client",
))


def trial_plan():
    arms = list(ARMS)
    for pair in range(acceptance.PAIRS + 1):
        first = pair % len(arms)
        for arm in arms[first:] + arms[:first]:
            yield "steady", pair, arm
    for pair in range(1, SLOW_PAIRS + 1):
        options = ("io_uring_immediate", "io_uring_coalesced")
        for arm in options if pair % 2 else options[::-1]:
            yield "slow-close", pair, arm


def trial_path(root, scenario, pair, arm):
    return root / "trials" / scenario / f"{pair:02d}-{arm}"


def check_variant_build(root, main_prefix, variant_prefix):
    acceptance.check_build(root, main_prefix)
    acceptance.check_build(root / "variant", variant_prefix)
    for name in ("package-cache.txt", "consumer-cache.txt"):
        core = acceptance.cmake_cache(root / "inputs" / name)
        variant = acceptance.cmake_cache(root / "variant" / "inputs" / name)
        keys = ("CMAKE_CXX_COMPILER", "CMAKE_CXX_FLAGS", "CMAKE_CXX_FLAGS_RELEASE", "CMAKE_BUILD_TYPE")
        acceptance.require(all(core[key] == variant[key] for key in keys), "compiler or flags changed")
    patch = (root / "variant" / PATCH).read_text(encoding="utf-8")
    actual = (root / "variant/source.diff").read_text(encoding="utf-8")
    check_delta(patch, actual)


def check_delta(patch, actual):
    headers = f"--- a/{CHANGED_SOURCE}\n+++ b/{CHANGED_SOURCE}\n"
    start = actual.index(headers)
    def edits(diff):
        return [line for line in diff.splitlines() if line.startswith(("+", "-"))]

    acceptance.require(patch.startswith(f"--- a/{CHANGED_SOURCE}\n+++ b/{CHANGED_SOURCE}\n")
                       and actual.startswith(f"diff --git a/{CHANGED_SOURCE} b/{CHANGED_SOURCE}\n")
                       and actual.count("\ndiff --git ") == 0 and edits(actual[start:]) == edits(patch),
                       "applied code differs from the isolated Send-flush change")


def control_diff(source, patch):
    # Keep the evidence in immediate -> coalesced order for existing replays.
    actual = subprocess.check_output(["git", "diff", "-R", "--src-prefix=b/", "--dst-prefix=a/",
                                      "--no-ext-diff", "--no-textconv", "--", CHANGED_SOURCE], cwd=source)
    check_delta(patch.read_text(encoding="utf-8"), actual.decode("utf-8"))
    return actual


def apply_immediate_control(source, patch):
    # The candidate already coalesces Sends. Only the reference checkout changes.
    subprocess.run(["git", "apply", "--reverse", "-C1", str(patch.resolve())], cwd=source, check=True)
    acceptance.command("git", "diff", "--check", cwd=source)
    control_diff(source, patch)


def validate_contracts(root):
    report = ET.parse(root / "variant/build/io-uring-contracts.xml").getroot()
    cases = list(report.iter("testcase"))
    names = {test.attrib["name"] for test in cases}
    acceptance.require(names == CONTRACTS and len(cases) == len(CONTRACTS)
                       and all(not list(report.iter(tag)) for tag in ("failure", "error", "skipped")),
                       "candidate io_uring contracts did not all pass")
    return sorted(names)


def summarize(root, cpus):
    trials = []
    for scenario, pair, arm in trial_plan():
        raw = acceptance.sample(trial_path(root, scenario, pair, arm), ARMS[arm], scenario,
                                cpus, profiling.STEADY_ROUNDS)
        if scenario == "steady":
            raw["owner_ns_per_echo"] = raw["owner_cpu_ms"] * 1e6 / ECHOES
        trials.append({"scenario": scenario, "pair": pair, "arm": arm, "metrics": raw})

    def group(scenario):
        result = {}
        for arm in ARMS:
            subset = [trial["metrics"] for trial in trials if trial["arm"] == arm
                      and trial["scenario"] == scenario and trial["pair"] > 0]
            if subset:
                result[arm] = {key: statistics.median(row[key] for row in subset) for key in subset[0]}
        return result

    trace = {}
    for arm in ("io_uring_immediate", "io_uring_coalesced"):
        path = root / "profiles" / arm
        acceptance.sample(path, "io_uring", "steady", cpus, profiling.TRACE_ROUNDS)
        trace[arm] = profiling.profile_syscalls(path, "io_uring")

    pairs = []
    for pair in range(1, acceptance.PAIRS + 1):
        rows = {trial["arm"]: trial["metrics"] for trial in trials
                if trial["scenario"] == "steady" and trial["pair"] == pair}
        original, candidate = rows["io_uring_immediate"], rows["io_uring_coalesced"]
        pairs.append({
            "pair": pair,
            "owner_cpu_change_percent": 100 * (candidate["owner_cpu_ms"] / original["owner_cpu_ms"] - 1),
            "p99_change_percent": 100 * (candidate["p99_us"] / original["p99_us"] - 1),
            "throughput_change_percent": 100 * (candidate["throughput_mib_s"] / original["throughput_mib_s"] - 1),
        })
    return {"steady_medians": group("steady"), "slow_close_medians": group("slow-close"),
            "steady_pair_changes": pairs, "trials": trials, "syscall_traces": trace,
            "variant_contracts": validate_contracts(root)}


def collect(args):
    root = args.output.resolve()
    host = acceptance.native_host(root)
    control = args.source.resolve()
    core = acceptance.command("git", "rev-parse", "HEAD", cwd=control)
    variant = acceptance.revision(args.variant_source.resolve())
    consumer_dir = Path(__file__).resolve().parent
    consumer = acceptance.revision(consumer_dir)
    acceptance.require(core == variant == args.expected_source and consumer == os.getenv("GITHUB_SHA", consumer),
                       "unexpected checkout for the paired comparison")
    status = acceptance.command("git", "status", "--porcelain", cwd=control)
    acceptance.require(status == f"M {CHANGED_SOURCE}", "expected only one modified reference source file")
    acceptance.command("git", "diff", "--cached", "--exit-code", cwd=control)
    (root / "variant" / PATCH).write_bytes((consumer_dir / PATCH).read_bytes())
    (root / "variant/source.diff").write_bytes(control_diff(control, consumer_dir / PATCH))
    acceptance.write_json(root / "host.json", host)

    main_prefix, variant_prefix = args.prefix.resolve(), args.variant_prefix.resolve()
    main_binary = acceptance.stage_build(root, args.package_build.resolve(),
                                         args.consumer_build.resolve(), main_prefix)
    variant_binary = acceptance.stage_build(root / "variant", args.variant_package_build.resolve(),
                                            args.variant_consumer_build.resolve(), variant_prefix)
    check_variant_build(root, str(main_prefix), str(variant_prefix))

    def executable(arm):
        return variant_binary if arm == "io_uring_coalesced" else main_binary

    cpus = host["pinned_cpus"]
    os.sched_setaffinity(0, cpus)
    for scenario, pair, arm in trial_plan():
        rounds = profiling.STEADY_ROUNDS if scenario == "steady" else None
        profiling.trial(executable(arm), ARMS[arm], scenario, trial_path(root, scenario, pair, arm), rounds)
    for arm in ("io_uring_immediate", "io_uring_coalesced"):
        profiling.trial(executable(arm), "io_uring", "steady", root / "profiles" / arm,
                        profiling.TRACE_ROUNDS, mode="syscalls", tool="strace")

    summary = summarize(root, cpus)
    acceptance.write_json(root / "summary.json", summary)
    acceptance.write_json(root / "manifest.json", {
        "schema": SCHEMA, "core_revision": core, "consumer_revision": consumer,
        "main_prefix": str(main_prefix), "variant_prefix": str(variant_prefix),
        "steady_rounds": profiling.STEADY_ROUNDS, "trace_rounds": profiling.TRACE_ROUNDS,
        "steady_pairs": acceptance.PAIRS, "slow_close_pairs": SLOW_PAIRS,
        "files": acceptance.file_manifest(root),
    })
    return summary


def verify(root):
    manifest = profiling.read_json(root / "manifest.json")
    acceptance.require(manifest["schema"] == SCHEMA
                       and manifest["files"] == acceptance.file_manifest(root), "inventory or digest mismatch")
    acceptance.require(all(re.fullmatch(r"[0-9a-f]{40}", manifest[key])
                           for key in ("core_revision", "consumer_revision")), "invalid revision")
    acceptance.require(
        (manifest["steady_rounds"], manifest["trace_rounds"], manifest["steady_pairs"], manifest["slow_close_pairs"])
        == (profiling.STEADY_ROUNDS, profiling.TRACE_ROUNDS, acceptance.PAIRS, SLOW_PAIRS), "workload changed")
    probe = profiling.read_json(root / "host-probe.json")
    host = profiling.read_json(root / "host.json")
    acceptance.check_native_kernel(probe)
    acceptance.require(all(host[key] == value for key, value in probe.items()), "host probe mismatch")
    cpus = host["pinned_cpus"]
    acceptance.require(len(cpus) == 2 and cpus == sorted(set(cpus))
                       and set(cpus) <= set(host["available_cpus"]), "invalid CPU affinity")
    check_variant_build(root, manifest["main_prefix"], manifest["variant_prefix"])
    summary = summarize(root, cpus)
    acceptance.require(summary == profiling.read_json(root / "summary.json"),
                       "variant summary differs from independently replayed evidence")
    return summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--verify-output", type=Path)
    mode.add_argument("--prepare-immediate", type=Path)
    arguments = ("output", "source", "package-build", "consumer-build", "prefix",
                 "variant-source", "variant-package-build", "variant-consumer-build", "variant-prefix")
    for name in arguments:
        parser.add_argument(f"--{name}", type=Path)
    parser.add_argument("--expected-source")
    parser.add_argument("--expected-consumer")
    args = parser.parse_args()
    if args.prepare_immediate:
        acceptance.require(acceptance.revision(args.prepare_immediate) == args.expected_source,
                           "unexpected reference checkout")
        apply_immediate_control(args.prepare_immediate, Path(__file__).resolve().with_name(PATCH))
        return
    if args.verify_output:
        acceptance.check_revisions(profiling.read_json(args.verify_output / "manifest.json"),
                                   args.expected_source, args.expected_consumer)
        summary = verify(args.verify_output.resolve())
        print("Independent replay passed for the isolated variant, contracts, ledgers and syscall traces")
    else:
        if not args.expected_source or not all(getattr(args, name.replace("-", "_")) for name in arguments):
            parser.error("collection requires both package checkouts, builds and prefixes")
        summary = collect(args)
    print(json.dumps({key: summary[key] for key in
                      ("steady_medians", "slow_close_medians", "steady_pair_changes", "variant_contracts")}, indent=2))
    for arm, trace in summary["syscall_traces"].items():
        print(arm, trace["syscalls"], trace["requested_sqes_histogram"])


if __name__ == "__main__":
    try:
        main()
    except (ValueError, KeyError, OSError, subprocess.SubprocessError, ET.ParseError) as error:
        sys.exit(str(error))
