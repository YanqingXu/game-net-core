# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""OL4.1 Windows attribution pair. Never issues an OL4 acceptance result."""

from __future__ import annotations

import argparse
from pathlib import Path
import platform

from run_gateway_resources import capture, save
from verify_gateway_allocations import SEGMENTS, verify_probe
from verify_gateway_resources import file_digest, policy
from verify_gateway_traces import require


def run(build: Path, directory: Path, windows: int) -> None:
    require(platform.system() == "Windows", "Windows diagnostic only")
    cache = (build/"CMakeCache.txt").read_text(encoding="utf-8", errors="replace").splitlines()
    require("GATEWAY_ALLOCATION_PROBE:BOOL=ON" in cache and "CMAKE_BUILD_TYPE:STRING=Release" in cache,
            "use the single-configuration Release diagnostic build")
    binary = (build/"gateway_consumer.exe").resolve(strict=True)
    directory.mkdir(parents=True, exist_ok=False)
    contract = directory/"policy.json"
    profile = policy("Windows", windows, file_digest(binary))
    save(contract, profile)
    for name in SEGMENTS:
        folder = directory/name
        capture(binary, folder, windows+profile["warmup"], profile, contract, probe=name)
        save(folder/"probe.json", dict(mode=name, sha256=file_digest(folder/"allocations.log")))
        result = verify_probe(folder)
        print(f"{name} matched {result['allocations']} large allocations and releases", flush=True)
    require(file_digest(binary) == profile["binary_sha256"], "diagnostic changed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--evidence-dir", type=Path, required=True)
    parser.add_argument("--windows", type=int, default=12)
    args = parser.parse_args()
    run(args.build_dir, args.evidence_dir, args.windows)
