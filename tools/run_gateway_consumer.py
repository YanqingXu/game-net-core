# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Build the standalone TCP gateway against exactly one installed package."""

from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from verify_gateway_traces import verify_report

SOURCE = Path(__file__).resolve().parents[1] / "tests/cmake/gateway_install_consumer"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prefix", required=True, type=Path)
    parser.add_argument("--evidence-dir", required=True, type=Path)
    parser.add_argument("--config", choices=("Debug", "Release"), default="Release")
    parser.add_argument("--generator")
    parser.add_argument("--architecture")
    parser.add_argument("--linux-ci", action="store_true", help="use the bounded Linux CI build driver")
    args = parser.parse_args()
    prefix = args.prefix.resolve(strict=True)
    configs = list(prefix.rglob("GameNetCoreConfig.cmake"))
    if len(configs) != 1 or not configs[0].resolve().is_relative_to(prefix):
        parser.error(f"expected one GameNetCoreConfig.cmake within {prefix}")
    evidence = args.evidence_dir.resolve()
    evidence.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="gateway-") as tmp:
        root = Path(tmp)
        src, build = root / "source", root / "gateway-build"
        src.mkdir()
        for name in (
            "CMakeLists.txt", "Gateway.h", "Gateway.cpp", "Peer.h", "main.cpp",
            "TcpPressure.cpp", "LogicPressure.cpp", "BroadcastPressure.cpp", "HandoffPressure.cpp",
            "ForcedStop.cpp", "PendingStop.cpp", "InterruptedStop.cpp",
        ):
            shutil.copyfile(SOURCE / name, src / name)
        configure = [
            "cmake", "-S", str(src), "-B", str(build),
            f"-DCMAKE_BUILD_TYPE={args.config}",
            f"-DGameNetCore_DIR={configs[0].parent}",
            "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
            "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF",
        ]
        if args.generator:
            configure.extend(["-G", args.generator])
        if args.architecture:
            configure.extend(["-A", args.architecture])
        subprocess.run(configure, cwd=root, check=True)
        if args.linux_ci:
            driver = Path(__file__).resolve().with_name("run_linux_ci_build.py")
            subprocess.run([sys.executable, str(driver), "build", str(build)], check=True)
        else:
            subprocess.run(
                ["cmake", "--build", str(build), "--config", args.config, "--parallel", "2"],
                cwd=root, check=True,
            )
        junit = root / "junit.xml"
        result = subprocess.run(
            [
                "ctest", "--test-dir", str(build), "-C", args.config,
                "--no-tests=error", "--output-on-failure",
                "--test-output-size-passed", "65536", "--test-output-size-failed", "65536",
                "--output-junit", str(junit), "--output-log", str(evidence / "ctest.log"),
            ],
            cwd=root, check=False,
        )
        if junit.exists():
            shutil.copyfile(junit, evidence / "junit.xml")
        result.check_returncode()
        verify_report(junit)
        print("Gateway traces verified. Duplicate receipt, wrong generation and missing terminal rejected.")


if __name__ == "__main__":
    main()
