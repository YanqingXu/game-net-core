#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Observe pinned Hub retirement phases; diagnostic results are not a promotion gate."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import statistics
import subprocess
import tarfile
import tempfile

import cpu_attribution as cpu
import hub_close_compare as compare
import run_acceptance as acceptance
import instrument_hub

HERE = Path(__file__).resolve().parent
HARNESS = HERE.parents[2]
BASELINE = compare.BASELINE
CANDIDATE = "4cb2da4f13b9665217fad1ec840daf1057393208"
PAIRS = 12
BUILD_MODES = ("control", "trace")
MODES = ("control", "trace", "sparse-control", "sparse-trace")
ARMS = ("baseline", "candidate")
SCHEMA = "gamenet.hub-retirement-probe-ablation.v1"
OBSERVER_FILES = ("hub_diagnostic.h", "instrument_hub.py", "hub_close_diagnose.py",
                  "hub_close_compare.py", "../listener_comparison.cpp", "churn/CMakeLists.txt")


def plan(repeat):
    for pair in range(PAIRS + 1):
        offset = (repeat + pair // 2) % len(MODES)
        modes = MODES[offset:] + MODES[:offset]
        arms = ARMS if (repeat + pair) % 2 else ARMS[::-1]
        for mode in modes:
            for arm in arms:
                yield pair, mode, arm


def path_for(root, pair, mode, arm):
    return root / "trials" / mode / f"{pair:02d}-{arm}"


def check_trace(doc):
    diagnostic = doc["diagnostic"]
    acceptance.require(diagnostic["schema"] == "hub-close-diagnostic.v1"
                       and diagnostic["count_columns"] ==
                       ["attempts", "scans", "passes", "visits", "zero_closing_visits"]
                       and len(diagnostic["peer_waves"]) == 4, "wrong diagnostic schema")
    acceptance.require(diagnostic["event_overflow"] == diagnostic["monitor_overflow"] ==
                       diagnostic["invalid_transitions"] == diagnostic["shadow_closing_final"] == 0,
                       "diagnostic overflow, invalid transition or unretired route")
    events = diagnostic["events"]
    acceptance.require(events and all(a["ns"] <= b["ns"] for a, b in zip(events, events[1:])),
                       "nonmonotonic owner events")
    acceptance.require(all(0 < start <= end for start, end in diagnostic["monitors"]),
                       "invalid monitor interval")
    for index, peer in enumerate(diagnostic["peer_waves"]):
        wave = index + 1
        acceptance.require(peer["wave"] == wave and 0 < peer["begin_ns"] < peer["end_ns"]
                           and peer["begin_ns"] < peer["retired_ns"]
                           and peer["cpu_begin_ns"] < peer["cpu_end_ns"]
                           and len(peer["closes"]) == 64, "invalid peer wave")
        previous = peer["begin_ns"]
        for start, end in peer["closes"]:
            acceptance.require(previous <= start <= end <= peer["end_ns"], "invalid peer close train")
            previous = end
        duration = (peer["retired_ns"] - peer["begin_ns"]) / 1000
        acceptance.require(abs(duration - doc["measurements"]["route_retirement_us"][index]) < 0.0011,
                           "diagnostic changed the retirement measurement")
        observed = [e for e in events if e["wave"] == wave and e["kind"] == "observed_close"]
        acceptance.require(len(observed) == 64 and
                           [e["detail"] for e in observed] == list(range(index * 64 + 1, wave * 64 + 1))
                           and observed[-1]["ns"] <= peer["retired_ns"], "incomplete wave close observation")
        for kind in ("eof", "closing", "finalize", "callback"):
            records = [e for e in events if e["wave"] == wave and e["kind"] == kind]
            acceptance.require(len(records) == 64 and
                               len({(e["slot"], e["generation"]) for e in records}) == 64,
                               f"incomplete unique {kind} route observation")


def summarize(root, repeat):
    rows = []
    for pair, mode, arm in plan(repeat):
        path = path_for(root, pair, mode, arm)
        metrics = compare.churn_sample(path)
        doc = cpu.read_json(path / "metrics.json")
        diagnostic = doc.get("diagnostic", {})
        acceptance.require(diagnostic.get("enabled", False) == mode.endswith("trace")
                           and doc["resource_probe_stride"] == (10 if mode.startswith("sparse-") else 1),
                           "wrong diagnostic mode")
        if mode.endswith("trace"):
            check_trace(doc)
        rows.append(dict(pair=pair, mode=mode, arm=arm, metrics=metrics))
    expected = {path_for(root, *item) for item in plan(repeat)}
    acceptance.require({p for p in (root / "trials").glob("*/*") if p.is_dir()} == expected,
                       "trial inventory mismatch")
    effects = {}
    for mode in MODES:
        effects[mode] = {}
        keys = rows[0]["metrics"].keys()
        for metric in keys:
            deltas = []
            for pair in range(1, PAIRS + 1):
                values = {r["arm"]: r["metrics"][metric] for r in rows
                          if r["pair"] == pair and r["mode"] == mode}
                deltas.append(100 * (values["candidate"] / values["baseline"] - 1))
            effects[mode][metric] = compare.paired_interval(deltas, PAIRS)
    return dict(trials=rows, effects=effects)


def prepare_source(original, revision, destination, output):
    acceptance.require(acceptance.revision(original) == revision, "unexpected original revision")
    destination.mkdir(parents=True)
    archive = output / "source.tar"
    subprocess.run(["git", "-c", "core.autocrlf=false", "archive", "--format=tar", "-o", archive,
                    revision], cwd=original, check=True)
    with tarfile.open(archive) as stream:
        stream.extractall(destination, filter="data")
    archive.unlink()


def build(original, revision, mode, arm, work, root):
    name = f"{mode}-{arm}"
    evidence = root / name
    evidence.mkdir()
    source = work / f"{name}-source"
    prepare_source(original, revision, source, evidence)
    shutil.copyfile(source / compare.HUB, evidence / "original-hub.cc")
    if mode == "trace":
        subprocess.run(["python3", "-B", HERE / "instrument_hub.py", source, "--output-manifest",
                        evidence / "overlay.json"], check=True)
    flags = f"-ffile-prefix-map={source}=/gamenet-source"
    if mode == "trace":
        flags += " -DGAMENET_HUB_DIAGNOSTIC=1"
    directory, prefix = work / f"{name}-build", work / f"{name}-prefix"
    def logged(name, command):
        cpu.command_logged(command, evidence / f"{name}.log", timeout=600)
    logged("configure", ["cmake", "-S", source, "-B", directory, "-G", "Ninja",
                         "-DCMAKE_BUILD_TYPE=Release", "-DGAMENET_ENABLE_EXPERIMENTAL=ON",
                         "-DGAMENET_BUILD_TESTING=OFF", "-DCMAKE_INSTALL_LIBDIR=lib",
                         f"-DCMAKE_INSTALL_PREFIX={prefix}", f"-DCMAKE_CXX_FLAGS={flags}"])
    logged("build", ["cmake", "--build", directory, "--parallel", "2"])
    logged("install", ["cmake", "--install", directory])
    consumer_build = work / f"{name}-consumer"
    logged("consumer-configure", ["cmake", "-S", HERE / "churn", "-B", consumer_build,
                                  "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                                  f"-DGameNetCore_DIR={prefix}/lib/cmake/GameNetCore",
                                  f"-DGAMENET_HUB_DIAGNOSTIC={'ON' if mode == 'trace' else 'OFF'}"])
    logged("consumer-build", ["cmake", "--build", consumer_build, "--parallel", "2", "--verbose"])
    for archive in acceptance.ARCHIVES:
        shutil.copyfile(prefix / "lib" / archive, evidence / archive)
    shutil.copyfile(source / compare.HUB, evidence / "compiled-hub.cc")
    shutil.copyfile(directory / "CMakeCache.txt", evidence / "package-cache.txt")
    shutil.copyfile(consumer_build / "CMakeCache.txt", evidence / "consumer-cache.txt")
    shutil.copyfile(consumer_build / "hub_churn", evidence / "hub_churn")
    acceptance.write_json(evidence / "identity.json", dict(revision=revision, mode=mode, arm=arm,
                           prefix=str(prefix), flags=flags))
    return consumer_build / "hub_churn"


def check_builds(root):
    core = None
    for mode in BUILD_MODES:
        for arm, revision in zip(ARMS, (BASELINE, CANDIDATE)):
            p = root / f"{mode}-{arm}"
            identity = cpu.read_json(p / "identity.json")
            acceptance.require(identity["revision"] == revision and identity["mode"] == mode
                               and identity["arm"] == arm, "source identity mismatch")
            acceptance.require(compare.source_blob((p / "original-hub.cc").read_bytes()) ==
                               compare.HUB_BLOBS[arm], "original Hub blob mismatch")
            cache = acceptance.cmake_cache(p / "package-cache.txt")
            for key, expected in acceptance.CORE_CACHE_KEYS.items():
                acceptance.require(cache[key] == expected, f"unexpected build {key}")
            consumer = acceptance.cmake_cache(p / "consumer-cache.txt")
            prefix = identity["prefix"]
            acceptance.require(cache["CMAKE_INSTALL_PREFIX"] == prefix and
                               cache["CMAKE_CXX_FLAGS"] == identity["flags"] and
                               consumer["GameNetCore_DIR"] == f"{prefix}/lib/cmake/GameNetCore"
                               and consumer["CMAKE_BUILD_TYPE"] == "Release"
                               and all("-DNDEBUG" in c["CMAKE_CXX_FLAGS_RELEASE"] for c in (cache, consumer))
                               and consumer["GAMENET_HUB_DIAGNOSTIC"] ==
                               ("ON" if mode == "trace" else "OFF"), "consumer configuration drift")
            log = (p / "consumer-build.log").read_text()
            acceptance.require(f"{prefix}/include" in log and all(
                f"{prefix}/lib/{a}" in log for a in acceptance.ARCHIVES), "non-installed linkage")
            data = (p / "libgamenet_core.a").read_bytes()
            acceptance.require(core is None or core == data, "unrelated Core archive changed")
            core = data
            if mode == "control":
                acceptance.require((p / "original-hub.cc").read_bytes() ==
                                   (p / "compiled-hub.cc").read_bytes(), "control source changed")
            else:
                with tempfile.TemporaryDirectory(prefix="hub-overlay-replay-") as temporary:
                    tree = Path(temporary)
                    hub = tree / compare.HUB
                    hub.parent.mkdir(parents=True)
                    hub.write_bytes((p / "original-hub.cc").read_bytes())
                    expected = instrument_hub.instrument(tree)
                    acceptance.require(cpu.read_json(p / "overlay.json") == expected and
                                       hub.read_bytes() == (p / "compiled-hub.cc").read_bytes(),
                                       "overlay differs from exact independently regenerated observations")


def collect(args):
    root, work = args.output.resolve(), args.work.resolve()
    root.mkdir(parents=True)
    work.mkdir(parents=True)
    acceptance.require(acceptance.revision(HERE) == args.expected_harness, "harness identity drift")
    (root / "observer").mkdir()
    for name in OBSERVER_FILES:
        shutil.copyfile(HERE / name, root / "observer" / Path(name).name)
    host = acceptance.native_host(root)
    acceptance.write_json(root / "host.json", host)
    binaries = {}
    for mode in BUILD_MODES:
        for arm, path, revision in zip(ARMS, (args.baseline, args.candidate), (BASELINE, CANDIDATE)):
            print(f"Building {mode} {arm}", flush=True)
            binaries[mode, arm] = build(path.resolve(), revision, mode, arm, work, root)
    check_builds(root)
    os.sched_setaffinity(0, host["pinned_cpus"])
    for pair, mode, arm in plan(args.repeat):
        path = path_for(root, pair, mode, arm)
        path.mkdir(parents=True)
        print(f"Pair {pair:02d} {mode} {arm}", flush=True)
        env = {**os.environ, "GAMENET_RESOURCE_PROBE_STRIDE":
               "10" if mode.startswith("sparse-") else "1"}
        cpu.command_logged([binaries[mode.split("-")[-1], arm], "io_uring"], path / "metrics.json",
                           path / "stderr.log", timeout=60, env=env)
        compare.churn_sample(path)
    result = summarize(root, args.repeat)
    acceptance.write_json(root / "summary.json", result)
    acceptance.write_json(root / "manifest.json", dict(schema=SCHEMA, baseline=BASELINE,
                          candidate=CANDIDATE, harness=args.expected_harness, repeat=args.repeat,
                          pairs=PAIRS, profile=compare.PROFILE["churn"],
                          order=list(plan(args.repeat)), files=acceptance.file_manifest(root)))
    return result


def verify(args):
    root = args.verify_output.resolve()
    info = cpu.read_json(root / "manifest.json")
    acceptance.require(info["schema"] == SCHEMA and info["baseline"] == BASELINE
                       and info["candidate"] == CANDIDATE and info["harness"] == args.expected_harness
                       and info["repeat"] == args.repeat and info["pairs"] == PAIRS
                       and info["profile"] == compare.PROFILE["churn"]
                       and info["order"] == [list(p) for p in plan(args.repeat)]
                       and info["files"] == acceptance.file_manifest(root), "manifest mismatch")
    for name in OBSERVER_FILES:
        acceptance.require((HERE / name).read_bytes() == (root / "observer" / Path(name).name).read_bytes(),
                           "replay observer differs from captured collector")
    host = cpu.read_json(root / "host.json")
    probe = cpu.read_json(root / "host-probe.json")
    acceptance.check_native_kernel(probe)
    acceptance.require(all(host[k] == v for k, v in probe.items())
                       and len(host["pinned_cpus"]) == 2
                       and host["cpu_topology"][0] != host["cpu_topology"][1], "native host mismatch")
    check_builds(root)
    result = summarize(root, args.repeat)
    acceptance.require(result == cpu.read_json(root / "summary.json"), "summary replay mismatch")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("baseline", "candidate", "work", "output", "verify-output"):
        parser.add_argument(f"--{key}", type=Path)
    parser.add_argument("--expected-harness", required=True)
    parser.add_argument("--repeat", type=int, choices=(1, 2), required=True)
    args = parser.parse_args()
    result = verify(args) if args.verify_output else collect(args)
    print(json.dumps(result["effects"], sort_keys=True))


if __name__ == "__main__":
    main()
