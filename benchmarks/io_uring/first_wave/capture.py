#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Measure a fixed installed package with an independent #47 observer."""

import argparse
import gzip
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

from first_wave import MODES, plan, require, summarize

HERE = Path(__file__).resolve().parent
BASE = "7e6bc57396e3b6a6e09438bb159b8c88e8e38e16"
OBSERVER = "6505e753a135f5141122f3b30851fd6a7e3c8303"
SOURCE = "eccc4384f7f73f0427fcaf08266703d6619153a7"
SCHEMA = "gamenet.hub-first-wave.v1"


def send_probe(probe, observer, work, inputs):
    tree = work / "cost-src"
    cmake = tree / "installed_acceptance/churn"
    original = observer / "benchmarks/io_uring"
    shutil.copytree(original / "installed_acceptance/churn", cmake)
    source = tree / "listener_comparison.cpp"
    shutil.copyfile(original / source.name, source)
    require(probe.ref.source_blob(source.read_bytes()) == SOURCE, "unexpected churn source")
    subprocess.run(["git", "apply", "--no-index", "--unidiff-zero", HERE / "send.patch"],
                   cwd=tree, check=True)
    shutil.copyfile(source, inputs / "send-source.cpp")
    prefix = work / "baseline-prefix"
    output = work / "cost-build"
    run = probe.ref.cpu.command_logged
    run(["cmake", "-S", cmake, "-B", output, "-G", "Ninja",
         "-DCMAKE_BUILD_TYPE=Release", "-DGAMENET_CHURN_SCHEDULER=ON",
         f"-DGameNetCore_DIR={prefix}/lib/cmake/GameNetCore"], inputs / "send-configure.log")
    run(["cmake", "--build", output, "--parallel", "2", "--target", "hub_schedule", "--verbose"],
        inputs / "send-build.log")
    shutil.copyfile(output / "hub_schedule", inputs / "send-probe")
    return output / "hub_schedule"


def check_build(probe, root):
    inputs = root / "baseline"
    acceptance = probe.acceptance
    package = acceptance.cmake_cache(inputs / "package-cache.txt")
    consumer = acceptance.cmake_cache(inputs / "consumer-cache.txt")
    prefix = package["CMAKE_INSTALL_PREFIX"]
    require(all(package.get(k) == v for k, v in acceptance.CORE_CACHE_KEYS.items())
            and consumer["CMAKE_BUILD_TYPE"] == "Release"
            and consumer["GameNetCore_DIR"] == f"{prefix}/lib/cmake/GameNetCore"
            and consumer["GAMENET_CHURN_SCHEDULER"] == "ON", "unexpected build")
    for filename, count in (("churn-build.log", 2), ("send-build.log", 1)):
        text = (inputs / filename).read_text()
        require(all(text.count(f"{prefix}/lib/{archive}") >= count
                    for archive in acceptance.ARCHIVES), "wrong installed archive")
    for name in (*acceptance.ARCHIVES, "hub_churn", "hub_schedule", "send-probe"):
        require((inputs / name).stat().st_size > 0, "missing binary " + name)


def record(binary, trial, data, perf):
    # Only record this workload and its threads. Drop the profiler's privileges
    # before executing the benchmark. Keep raw stacks separate from scored runs.
    target = ["/usr/bin/setpriv", "--reuid", str(os.getuid()), "--regid", str(os.getgid()),
              "--clear-groups", "--", "/usr/bin/env", "GAMENET_SPLIT_ROUND=1", binary, "io_uring"]
    command = ["sudo", "-n", perf, "record", "--clockid", "mono", "-e", "cpu-clock",
               "-F", "2999", "--call-graph", "dwarf,4096", "-o", data, "--", *target]
    with (trial / "metrics.json").open("wb") as out, (trial / "perf.log").open("wb") as log:
        subprocess.run(command, stdout=out, stderr=log, cwd=trial, check=True, timeout=90)
        with subprocess.Popen(["sudo", "-n", perf, "script", "-i", data, "--ns", "-F",
                               "pid,tid,time,event,ip,sym,dso"], stdout=subprocess.PIPE,
                              stderr=log, cwd=trial) as script:
            with gzip.open(trial / "stacks.gz", "wb", compresslevel=3) as stream:
                shutil.copyfileobj(script.stdout, stream)
            require(script.wait(timeout=60) == 0, "perf script failed")


def identity(probe, args, root):
    return dict(schema=SCHEMA, source=BASE, observer=OBSERVER, driver=args.driver,
                repeat=args.repeat, profile=probe.PARAMS, files=probe.acceptance.file_manifest(root))


def collect(probe, args, root):
    acceptance = probe.acceptance
    save = acceptance.write_json
    work = args.work.resolve()
    work.mkdir(parents=True)
    root.mkdir(parents=True)
    require(acceptance.revision(args.package) == BASE, "wrong library commit")
    host = acceptance.native_host(root)
    perf, host["perf_version"] = probe.ref.cpu.resolve_perf()
    cpus = host["pinned_cpus"]
    require(sys.byteorder == "little" and host["cpu_topology"][0] != host["cpu_topology"][1],
            "two distinct cores on native little-endian Linux required")
    save(root / "host.json", host)
    save(root / "calibration.json", [probe.calibrate(cpu) for cpu in cpus])
    build = probe.build(args.package.resolve(), "baseline", work, root, "")
    sends = send_probe(probe, args.observer.resolve(), work, root / "baseline")
    check_build(probe, root)
    os.sched_setaffinity(0, cpus)
    order = []
    for i, mode in plan(args.repeat):
        trial = root / f"{i:02}-{mode}"
        trial.mkdir()
        print(f"trial {i:02} {mode}", flush=True)
        if mode == "stacks":
            record(build / "hub_schedule", trial, work / f"perf-{i:02}.data", perf)
        else:
            binary = {"control": build / "hub_churn", "split": build / "hub_schedule",
                      "send": sends}[mode]
            with (trial / "metrics.json").open("wb") as out:
                subprocess.run([binary, "io_uring"], cwd=trial, env=dict(os.environ, GAMENET_SPLIT_ROUND="1"),
                               stdout=out, timeout=60, check=True)
        order.append([i, mode])
    save(root / "order.json", order)
    save(root / "summary.json", summarize(probe, root, args.repeat))
    save(root / "manifest.json", identity(probe, args, root))


def verify(probe, args, root):
    read = probe.ref.cpu.read_json
    require(read(root / "manifest.json") == identity(probe, args, root), "incomplete or modified evidence")
    kernel, host = (read(root / f"{name}.json") for name in ("host-probe", "host"))
    probe.acceptance.check_native_kernel(kernel)
    require(all(kernel[k] == host[k] for k in kernel) and len(host["pinned_cpus"]) == 2
            and set(host["pinned_cpus"]) <= set(host["available_cpus"])
            and host["cpu_topology"][0] != host["cpu_topology"][1], "host mismatch")
    calibration = read(root / "calibration.json")
    require(len(calibration) == 2, "missing CPU calibration")
    for row in calibration:
        probe.check_calibration(row)
    check_build(probe, root)
    require(read(root / "order.json") == [list(t) for t in plan(args.repeat)], "order mismatch")
    result = summarize(probe, root, args.repeat)
    require(result == read(root / "summary.json"), "summary mismatch")
    print(host["cpu_model"], host["kernel"], host["pinned_cpus"])
    print(json.dumps(result["medians"], indent=2))
    for key, counts in result["samples"].items():
        print(key, {k: v for k, v in counts.items() if not k.startswith("leaf ")})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--observer", type=Path, required=True)
    parser.add_argument("--driver", required=True)
    parser.add_argument("--package", type=Path)
    parser.add_argument("--work", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--repeat", type=int, choices=(1, 2), required=True)
    parser.add_argument("--verify", action="store_true")
    args = parser.parse_args()
    sys.path.insert(0, str(args.observer.resolve() / "benchmarks/io_uring/installed_acceptance"))
    import hub_scheduler as probe
    require(probe.acceptance.revision(args.observer) == OBSERVER, "wrong observer checkout")
    root = args.output.resolve()
    if args.verify:
        verify(probe, args, root)
    else:
        require(args.package and args.work and probe.acceptance.revision(HERE) == args.driver,
                "clean driver and pinned package required")
        collect(probe, args, root)


if __name__ == "__main__":
    main()
