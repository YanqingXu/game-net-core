#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Counterfactual only. Never install the ACK hint into the shipping package."""

import argparse
import json
import os
from pathlib import Path
import shutil
from statistics import median
import struct
import subprocess
import sys

from capture import BASE, OBSERVER, HERE, SOURCE, check_build, send_probe
from first_wave import analyze, require, WAVES, LANES

SCHEMA = "gamenet.hub-first-ack.v1"
ARMS = ("baseline", "hint")
COUNTS = {"control": 12, "send": 12, "fragment": 4}
HUB = {"baseline": "fd0be00a8c4076425485e6329d0bda27b32dc412",
       "hint": "c2441861d879932824705c0b22831c508523916e"}
SEND = "277ba7886e72ae12026694f9cde347f07af502c2"
FRAGMENT = "894b9950a2cac1efee8d306c0cc2121220579fad"


def pairs(repeat):
    for i in range(13):
        for offset, mode in enumerate(COUNTS):
            if i > COUNTS[mode]:
                continue
            for arm in (ARMS if (i + repeat + offset) % 2 else ARMS[::-1]):
                yield i, mode, arm


def guard(before_us, after_us):
    # A gross split-frame stall vetoes adoption even if all echos are correct.
    # This diagnostic tripwire does not define an HP0 promotion rule.
    return not (after_us - before_us > 1000 and after_us > 2 * before_us)


def contrast(before, after, metric):
    if metric in ("first_p99_us", "new_us", "kept_us", "send_wall_us", "fragment_us", "shutdown_ms"):
        return after - before
    require(before > 0, "empty denominator")
    return 100 * (after / before - 1)


def apply(directory, name):
    subprocess.run(["git", "apply", "--no-index", "--unidiff-zero", HERE / name],
                   cwd=directory, check=True)


def fragment_probe(probe, observer, work, inputs):
    tree = work / "frame-src"
    cmake = tree / "installed_acceptance/churn"
    source = tree / "listener_comparison.cpp"
    old = observer / "benchmarks/io_uring"
    shutil.copytree(old / "installed_acceptance/churn", cmake)
    shutil.copyfile(old / source.name, source)
    require(probe.ref.source_blob(source.read_bytes()) == SOURCE, "unexpected observer")
    apply(tree, "fragment.patch")
    shutil.copyfile(source, inputs / "frame-source.cpp")
    prefix, output = work / "baseline-prefix", work / "frame-build"
    run = probe.ref.cpu.command_logged
    run(["cmake", "-S", cmake, "-B", output, "-G", "Ninja",
         "-DCMAKE_BUILD_TYPE=Release", "-DGAMENET_CHURN_SCHEDULER=ON",
         f"-DGameNetCore_DIR={prefix}/lib/cmake/GameNetCore"], inputs / "frame-configure.log")
    run(["cmake", "--build", output, "--target", "hub_churn", "--parallel", "2", "--verbose"],
        inputs / "frame-build.log")
    shutil.copyfile(output / "hub_churn", inputs / "frame-probe")
    return output / "hub_churn"


def build(probe, args, work, root):
    original, patched = args.package.resolve(), work / "candidate"
    shutil.copytree(original, patched, ignore=shutil.ignore_patterns(".git"), symlinks=True)
    apply((patched / probe.ref.HUB).parent, "ack.patch")
    flags = f"-ffile-prefix-map={original}=/gamenet-source -ffile-prefix-map={patched}=/gamenet-source"
    binaries = {}
    for arm, src in zip(ARMS, (original, patched)):
        directory = work / arm
        directory.mkdir()
        (root / arm).mkdir()
        churn = probe.build(src, "baseline", directory, root / arm, flags)
        inputs = root / arm / "baseline"
        binaries[arm] = dict(control=churn / "hub_churn",
                             send=send_probe(probe, args.observer.resolve(), directory, inputs),
                             fragment=fragment_probe(probe, args.observer.resolve(), directory, inputs))
    check_pair(probe, root)
    return binaries


def check_pair(probe, root):
    for arm in ARMS:
        check_build(probe, root / arm)
        inputs = root / arm / "baseline"
        for path, expected in (("Hub.cc", HUB[arm]), ("send-source.cpp", SEND),
                               ("frame-source.cpp", FRAGMENT)):
            require(probe.ref.source_blob((inputs / path).read_bytes()) == expected, "source drift " + path)
        package = probe.acceptance.cmake_cache(inputs / "package-cache.txt")
        log = (inputs / "frame-build.log").read_text()
        require(all(f"{package['CMAKE_INSTALL_PREFIX']}/lib/{a}" in log for a in probe.acceptance.ARCHIVES),
                "fragment probe linked wrong library")
    def same(name):
        return (root / "baseline/baseline" / name).read_bytes() == (root / "hint/baseline" / name).read_bytes()
    core, uring = probe.acceptance.ARCHIVES
    require(same(core) and not same(uring), "expected identical Core and distinct Hub")


def trial(probe, directory, mode):
    values, _ = analyze(probe, directory, "send" if mode == "send" else "control")
    require((directory / "fragment-ns.txt").exists() == (mode == "fragment"), "wrong split-frame arm")
    latency = [v for v, in struct.iter_unpack("<Q", (directory / "rtt.bin").read_bytes())]
    values["first_absolute_p99_us"] = median(
        sorted(latency[w * LANES:(w + 1) * LANES])[253] for w in WAVES)
    if mode == "fragment":
        values["fragment_us"] = int((directory / "fragment-ns.txt").read_text()) / 1000
        require(values["fragment_us"] > 0, "missing fragment interval")
    return values


def summarize(probe, root, repeat):
    rows = []
    for i, mode, arm in pairs(repeat):
        observed = trial(probe, root / f"{i:02}-{mode}-{arm}", mode)
        if i:
            rows.append(dict(run=i, mode=mode, arm=arm, **observed))
    results = {}
    for mode, count in COUNTS.items():
        selected = [[r for r in rows if r["mode"] == mode and r["arm"] == arm] for arm in ARMS]
        require(all([r["run"] for r in group] == list(range(1, count + 1)) for group in selected),
                "invalid pair coverage")
        stats = {}
        keys = ["first_p99_us", "first_absolute_p99_us", "p999_us", "owner_ns_per_echo",
                "workload_mib_s", "echo_mib_s", "slowest_retirement_us", "slowest_recovery_ms", "shutdown_ms"]
        if mode == "send":
            keys.extend(["send_wall_us", "new_us", "kept_us"])
        if mode == "fragment":
            keys = ["fragment_us"]
        for key in keys:
            before, after = ([r[key] for r in group] for group in selected)
            effects = [contrast(a, b, key) for a, b in zip(before, after)]
            stats[key] = dict(baseline=median(before), hint=median(after),
                              **probe.ref.paired_interval(effects, count))
        results[mode] = stats
    times = results["fragment"]["fragment_us"]
    return dict(paired=results, split_guard=guard(times["baseline"], times["hint"]), trials=rows)


def metadata(args, probe, root):
    return dict(schema=SCHEMA, base=BASE, observer=OBSERVER, driver=args.driver, repeat=args.repeat,
                profile=probe.PARAMS, arms=HUB, counts=COUNTS, files=probe.acceptance.file_manifest(root))


def collect(args, probe, root):
    from split_request import collect as split_control

    save = probe.acceptance.write_json
    work = args.work.resolve()
    root.mkdir(parents=True)
    work.mkdir(parents=True)
    require(probe.acceptance.revision(args.package) == BASE and
            probe.acceptance.revision(HERE) == args.driver, "checkout mismatch")
    host = probe.acceptance.native_host(root)
    require(host["cpu_topology"][0] != host["cpu_topology"][1] and sys.byteorder == "little", "bad host")
    save(root / "host.json", host)
    cpus = host["pinned_cpus"]
    save(root / "calibration.json", [probe.calibrate(cpu) for cpu in cpus])
    binaries = build(probe, args, work, root)
    os.sched_setaffinity(0, cpus)
    save(root / "socket-control.json", split_control())
    order = []
    for i, mode, arm in pairs(args.repeat):
        trial_dir = root / f"{i:02}-{mode}-{arm}"
        trial_dir.mkdir()
        print(i, mode, arm, flush=True)
        with (trial_dir / "metrics.json").open("wb") as out:
            subprocess.run([binaries[arm][mode], "io_uring"], cwd=trial_dir, stdout=out,
                           check=True, timeout=60, env=dict(os.environ, GAMENET_SPLIT_ROUND="1"))
        order.append([i, mode, arm])
    save(root / "order.json", order)
    save(root / "summary.json", summarize(probe, root, args.repeat))
    save(root / "manifest.json", metadata(args, probe, root))


def verify(args, probe, root):
    read = probe.ref.cpu.read_json
    require(read(root / "manifest.json") == metadata(args, probe, root), "evidence mismatch")
    host, kernel = (read(root / f"{k}.json") for k in ("host", "host-probe"))
    probe.acceptance.check_native_kernel(kernel)
    require(all(host[k] == v for k, v in kernel.items()) and len(host["pinned_cpus"]) == 2
            and set(host["pinned_cpus"]) <= set(host["available_cpus"])
            and host["cpu_topology"][0] != host["cpu_topology"][1], "host mismatch")
    calibration = read(root / "calibration.json")
    require(len(calibration) == 2, "missing calibration")
    for row in calibration:
        probe.check_calibration(row)
    require(read(root / "order.json") == [list(t) for t in pairs(args.repeat)], "execution order")
    check_pair(probe, root)
    control = read(root / "socket-control.json")
    keys = {f"nodelay={a},hint={b}" for a in range(2) for b in range(2)}
    require(set(control["values"]) == keys and all(len(v) == 12 and min(v) > 0
            and median(v) == control["medians"][k] for k, v in control["values"].items()), "socket control")
    rebuilt = summarize(probe, root, args.repeat)
    require(rebuilt == read(root / "summary.json"), "replay mismatch")
    print(host["cpu_model"], host["kernel"], host["pinned_cpus"])
    for mode, metrics in rebuilt["paired"].items():
        for key, values in metrics.items():
            print(mode, key, values["baseline"], values["hint"], values["paired_median"], values["bootstrap_95"])
    print("split_guard", rebuilt["split_guard"], "socket control", control["medians"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", type=Path)
    parser.add_argument("--work", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--observer", type=Path, required=True)
    parser.add_argument("--driver", required=True)
    parser.add_argument("--repeat", type=int, choices=[1, 2], required=True)
    parser.add_argument("--verify", action="store_true")
    args = parser.parse_args()
    sys.path.insert(0, str(args.observer.resolve() / "benchmarks/io_uring/installed_acceptance"))
    import hub_scheduler as probe
    require(probe.acceptance.revision(args.observer) == OBSERVER, "wrong observer")
    if args.verify:
        verify(args, probe, args.output.resolve())
    else:
        collect(args, probe, args.output.resolve())
