#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Native-only, balanced comparison of preallocated and baseline io_uring queues."""

import argparse
import csv
import json
import os
from pathlib import Path
import shutil
from statistics import median
import subprocess
import sys
import xml.etree.ElementTree as ET

from summarize_queue_native import ARMS, METRICS, PAIRS, check_metrics, read_run, require


DRIVER = Path(__file__).resolve().parents[2]
REVISIONS = {
    "baseline": "cb6600a251f503b1c8e0dfa94cfc02ef6eaf6af2",
    "candidate": "60cfb51bad4054fc9eec4143dadf9e6bf32c34b6",
    "observer": "6505e753a135f5141122f3b30851fd6a7e3c8303",
}
SOURCES = {
    "Hub.cc": ("IoUringTcpConnectionHub.cc",
               "d36a557a66e68e650aa30a6a44baef4d1e36423c",
               "d36a557a66e68e650aa30a6a44baef4d1e36423c"),
    "Engine.cc": ("IoUringCompletionEngine.cc",
                  "0796cc86288c9574c068ee458439c674e7f0c184",
                  "e5b487a4f4c38698f1b0a5bbcde3838b38a462e1"),
}


def plan(repeat):
    for offset, kind in enumerate(METRICS):
        for pair in range(PAIRS + 1):
            order = ARMS if (pair + repeat + offset) % 2 == 0 else ARMS[::-1]
            for arm in order:
                yield kind, pair, arm


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def trial(root, kind, pair, arm):
    return root / "trials" / kind / f"{pair:02d}-{arm}"


def check_storage(path):
    # Both arms already contain PR #49. Dispatch also covers payload copies
    # and loop overhead, so keep these counts separate from queue-only tests.
    with path.open(encoding="utf-8") as stream:
        rows = list(csv.DictReader(stream))
    expected = [(4096, 1, 4096, "rejected")]
    for frame, count, cap in ((64, 1, 64), (64, 8, 64), (4096, 1, 4096),
                              (4096, 8, 4096), (32768, 1, 4096)):
        phases = ("first", "queued", "dispatch") if count > 1 else ("first", "dispatch")
        expected.extend((frame, count, cap, phase) for phase in phases)
    require(len(rows) == len(expected), "incomplete storage probe")
    for row, (size, count, cap, phase) in zip(rows, expected):
        require((int(row["frame_bytes"]), int(row["frames"]), int(row["cap"]), row["phase"])
                == (size, count, cap, phase), "storage profile changed")
        fields = ("new_calls", "new_bytes", "memcpy_bytes", "memmove_bytes", "memset_bytes")
        require(all(int(row[field]) >= 0 for field in fields), "negative storage count")
        calls = int(row["new_calls"])
        copied = int(row["memcpy_bytes"]) + int(row["memmove_bytes"])
        if phase == "rejected":
            require(int(row["send_cqes"]) == calls == copied == 0,
                    "budget rejection allocated, copied or submitted")
        else:
            require(int(row["send_cqes"]) >= size * count // cap, "missing Send CQEs")
            if phase == "first" and size <= cap:
                require(calls == 1 and copied == size, "immediate Send storage changed")


def check_inputs(root, acceptance, ref):
    host = read(root / "host.json")
    acceptance.check_native_kernel(host)
    require(len(set(host["pinned_cpus"])) == 2 and host["cpu_topology"][0] != host["cpu_topology"][1],
            "need two distinct cores")
    for i, arm in enumerate(ARMS):
        inputs = root / arm
        for filename, (_, *blobs) in SOURCES.items():
            require(ref.source_blob((inputs / filename).read_bytes()) == blobs[i],
                    f"unexpected {arm} {filename}")
        package = acceptance.cmake_cache(inputs / "package-cache.txt")
        consumer = acceptance.cmake_cache(inputs / "consumer-cache.txt")
        prefix = package["CMAKE_INSTALL_PREFIX"]
        log = (inputs / "churn-build.log").read_text(encoding="utf-8")
        require(all(package.get(k) == v for k, v in acceptance.CORE_CACHE_KEYS.items())
                and consumer["CMAKE_BUILD_TYPE"] == "Release"
                and consumer["GAMENET_CHURN_SCHEDULER"] == "ON"
                and consumer["GameNetCore_DIR"] == f"{prefix}/lib/cmake/GameNetCore"
                and all(log.count(f"{prefix}/lib/{lib}") >= 2 for lib in acceptance.ARCHIVES),
                "wrong package, observer or build configuration")
        tests = list(ET.parse(inputs / "contracts.xml").iter("testcase"))
        expected = set(ref.cpu_variant.CONTRACTS) | {"contract.io_engine.test_io_uring_zero_progress_probe"}
        require(len(tests) == len(expected) == 12 and {t.get("name") for t in tests} == expected
                and all(t.get("status") == "run" and not any(t.find(k) is not None
                        for k in ("error", "skipped", "failure")) for t in tests),
                "incomplete or failed io_uring contracts")
        check_storage(inputs / "counts.csv")
    core = acceptance.ARCHIVES[0]
    require((root / "baseline" / core).read_bytes() == (root / "candidate" / core).read_bytes(),
            "Core archives differ")
    require(read(root / "baseline/headers.json") == read(root / "candidate/headers.json"),
            "installed headers differ")


def build(source, arm, work, root, flags, probe):
    inputs = root / arm
    consumer = probe.build(source, arm, work, root, flags)
    prefix = work / f"{arm}-prefix"
    package = work / f"{arm}-package"
    shutil.copyfile(source / "src/experimental/io_uring/IoUringCompletionEngine.cc", inputs / "Engine.cc")
    probe.write_json(inputs / "headers.json", probe.acceptance.file_manifest(prefix / "include"))

    def run(name, *cmd):
        probe.ref.cpu.command_logged(cmd, inputs / name, timeout=600)

    # Test the frozen source after staging its uninstrumented Release archives.
    run("test-config.log", "cmake", "-S", source, "-B", package, "-DGAMENET_BUILD_TESTING=ON")
    run("test-build.log", "cmake", "--build", package, "--target", "gamenet_io_uring_contracts", "-j", "3")
    run("test.log", "ctest", "--test-dir", package, "-L", "experimental", "--timeout", "30",
        "--no-tests=error", "--output-on-failure", "--output-junit", inputs / "contracts.xml")
    for label, name in (("steady", "shared_tcp_hub"), ("counts", "send_storage_probe")):
        wraps = ["-Wl,--wrap=_Znwm,--wrap=memcpy,--wrap=memmove,--wrap=memset"] if label == "counts" else []
        run(f"{label}-build.log", "c++", "-std=c++23", "-O3", "-DNDEBUG",
            "-DGAMENET_EXPERIMENTAL_IO_URING=1", '-DGAMENET_BENCHMARK_BUILD_TYPE="Release"',
            "-I", prefix / "include", DRIVER / f"benchmarks/io_uring/{name}.cpp",
            *(prefix / "lib" / a for a in reversed(probe.acceptance.ARCHIVES)), "-pthread", *wraps,
            "-o", consumer / label)
        shutil.copyfile(consumer / label, inputs / label)
    run("counts.csv", consumer / "counts")
    return consumer


def measure(root, binaries, host, repeat, write):
    import resource

    pinned = set(host["pinned_cpus"])
    os.sched_setaffinity(0, pinned)
    order = []
    for kind, pair, arm in plan(repeat):
        require(os.sched_getaffinity(0) == pinned, "affinity changed")
        path = trial(root, kind, pair, arm)
        path.mkdir(parents=True)
        command = ([binaries[arm] / "hub_churn", "io_uring"] if kind == "churn" else
                   [binaries[arm] / "steady", "256", "500", kind])
        with (path / "metrics.json").open("wb") as out, (path / "stderr.log").open("wb") as err:
            before = resource.getrusage(resource.RUSAGE_CHILDREN)
            subprocess.run(command, cwd=path, stdout=out, stderr=err, check=True, timeout=60)
            after = resource.getrusage(resource.RUSAGE_CHILDREN)
        write(path / "usage.json", dict(user=after.ru_utime - before.ru_utime,
                                         system=after.ru_stime - before.ru_stime))
        order.append([kind, pair, arm])
        print(kind, pair, arm, flush=True)
    write(root / "order.json", order)


def replay(root, repeat, probe, validator):
    check_inputs(root, probe.acceptance, probe.ref)
    require(read(root / "order.json") == [list(p) for p in plan(repeat)], "trial order changed")
    trials = []
    for kind, pair, arm in plan(repeat):
        path = trial(root, kind, pair, arm)
        doc = read(path / "metrics.json")
        m = doc["measurements"]
        if kind == "churn":
            probe.analyze(path, "control")
            stats = probe.ref.churn_sample(path)
            waves = m["route_retirement_us"]
            stats.update(first_wave_us=waves[0], later_median_us=median(waves[1:]),
                         listener_shutdown_ms=m["listener_shutdown_milliseconds"],
                         server_shutdown_ms=m["server_shutdown_milliseconds"])
            stats.update({f"wave{i}_us": t for i, t in enumerate(waves, 1)})
        else:
            validator.validate_document(doc, require_release=True)
            require(doc["parameters"] == dict(connections=256, round_trips_per_connection=500,
                                              payload_bytes=int(kind)), "steady profile changed")
            usage = read(path / "usage.json")
            stats = dict(proc_cpu_ns_per_rtt=(usage["user"] + usage["system"]) * 1e9 / 128000,
                         rtt_per_second=m["round_trips_per_second"],
                         p99_us=m["p99_latency_us"], p999_us=m["p999_latency_us"])
        check_metrics(kind, stats)
        trials.append(dict(kind=kind, pair=pair, arm=arm, metrics=stats))
    return dict(repeat=repeat, trials=trials)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--observer", type=Path, required=True)
    parser.add_argument("--driver", required=True)
    parser.add_argument("--root", required=True, type=Path)
    parser.add_argument("--work", type=Path)
    parser.add_argument("--repeat", type=int, choices=(1, 2), required=True)
    parser.add_argument("--verify", action="store_true")
    args = parser.parse_args()
    root = args.root.resolve()
    observer = args.observer.resolve()
    sys.path.insert(0, str(observer / "benchmarks/io_uring/installed_acceptance"))
    import hub_scheduler as probe
    sys.path.insert(0, str(DRIVER / "tools"))
    import validate_io_uring_shared_hub_benchmark as validator
    acc = probe.acceptance
    identity = dict(driver=args.driver, repeat=args.repeat, **REVISIONS)
    if not args.verify:
        root.mkdir(parents=True)
        work = args.work.resolve()
        work.mkdir(parents=True)
        sources = {arm: Path(arm).resolve() for arm in ARMS}
        require(acc.revision(DRIVER) == args.driver and acc.revision(observer) == REVISIONS["observer"]
                and all(acc.revision(src) == REVISIONS[arm] for arm, src in sources.items()),
                "unexpected checkout")
        host = acc.native_host(root)
        require(sys.byteorder == "little", "need little-endian RTTs")
        acc.write_json(root / "host.json", host)
        flags = " ".join(f"-ffile-prefix-map={p}=/gamenet-source" for p in sources.values())
        binaries = {arm: build(src, arm, work, root, flags, probe) for arm, src in sources.items()}
        check_inputs(root, acc, probe.ref)
        measure(root, binaries, host, args.repeat, acc.write_json)
        acc.write_json(root / "summary.json", replay(root, args.repeat, probe, validator))
        acc.write_json(root / "manifest.json", dict(identity=identity, files=acc.file_manifest(root)))
    require(read(root / "manifest.json") == dict(identity=identity, files=acc.file_manifest(root)),
            "file manifest or revision mismatch")
    require(replay(root, args.repeat, probe, validator) == read(root / "summary.json"),
            "metrics or RTT replay mismatch")
    read_run(root / "summary.json", args.repeat)
    print(f"Verified {len(list(plan(args.repeat)))} runs for repeat {args.repeat}")


if __name__ == "__main__":
    main()
