# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Run independent full rounds or a continuous installed gateway process."""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import time

from verify_gateway_traces import SCENARIOS, require, verify_mixed, verify_report


def run(args: argparse.Namespace) -> None:
    build = args.build_dir.resolve(strict=True)
    # -C selects the configuration only for multi-config generators.
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace")
    settings = {line.split(":", 1)[0]: line.split("=", 1)[1] for line in cache.splitlines()
                if line.startswith(("CMAKE_CONFIGURATION_TYPES:", "CMAKE_BUILD_TYPE:")) and "=" in line}
    configs = settings.get("CMAKE_CONFIGURATION_TYPES", "").split(";")
    if configs != [""]:
        require("Release" in configs, "Release configuration unavailable")
    else:
        require(settings.get("CMAKE_BUILD_TYPE") == "Release", "expected a Release build")
    evidence = args.evidence_dir.resolve()
    evidence.mkdir(parents=True, exist_ok=False)
    ctest = ["ctest", "--test-dir", str(build), "-C", "Release"]
    inventory = subprocess.check_output([*ctest, "--show-only=json-v1"])
    (evidence / "inventory.json").write_bytes(inventory)
    tests = json.loads(inventory)["tests"]
    names = [t["name"].removeprefix("gateway.") for t in tests]
    require(len(names) == len(SCENARIOS) and set(names) == SCENARIOS, "unexpected CTest selection")
    binary = Path(tests[0]["command"][0]).resolve(strict=True)
    require(all(t["command"] == [tests[0]["command"][0], name] and t["name"] == "gateway." + name
                for t, name in zip(tests, names)), "unexpected gateway test command")
    digest = hashlib.sha256(binary.read_bytes()).hexdigest()
    begin = time.monotonic()
    summary = {"binary_sha256": digest, "scenarios": names, "started_unix": time.time()}
    (evidence / "start.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    if args.rounds:
        for number in range(1, args.rounds + 1):
            report = evidence / f"round-{number:03}.xml"
            with report.with_suffix(".log").open("wb") as log:
                subprocess.run([*ctest, "--output-on-failure", "--no-tests=error",
                                "--test-output-size-passed", "65536", "--test-output-size-failed", "65536",
                                "--output-junit", str(report)], stdout=log, stderr=subprocess.STDOUT,
                               check=True, timeout=120)
            verify_report(report)
            print(f"verified round {number}/{args.rounds}", flush=True)
        summary["rounds"] = args.rounds
        summary["cases"] = args.rounds * len(names)
    else:
        trace = evidence / "mixed.log"
        with trace.open("wb") as log:
            subprocess.run([str(binary), "--mixed", str(args.seconds), *names], cwd=build,
                           stdout=log, stderr=subprocess.STDOUT, check=True, timeout=args.seconds + 120)
        require(time.monotonic() - begin >= args.seconds, "process exited before deadline")
        with trace.open(encoding="utf-8") as log:
            cycles, elapsed = verify_mixed(log, args.seconds)
        summary.update(cycles=cycles, elapsed_ms=elapsed, cases=cycles * len(names))
    require(hashlib.sha256(binary.read_bytes()).hexdigest() == digest, "binary changed during run")
    summary["wall_seconds"] = time.monotonic() - begin
    (evidence / "verified.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print(json.dumps(summary), flush=True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", required=True, type=Path)
    parser.add_argument("--evidence-dir", required=True, type=Path, help="new directory for this run")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--rounds", type=int, help="complete isolated CTest rounds (GW5 uses 50)")
    mode.add_argument("--seconds", type=int, help="minimum single-process duration (GW5 uses 1800)")
    args = parser.parse_args()
    if (args.rounds if args.rounds is not None else args.seconds) <= 0:
        parser.error("supply a positive round count or duration")
    run(args)


if __name__ == "__main__":
    main()
