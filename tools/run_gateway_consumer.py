# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Build the standalone TCP gateway against exactly one installed package."""

from __future__ import annotations

import argparse
from contextlib import nullcontext
import json
import shutil
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET
from pathlib import Path

from verify_gateway_burst import verify_burst
from verify_gateway_client import consumer_binary, verify_client
from verify_gateway_online import file_digest
from verify_gateway_recovery import verify_recovery
from verify_gateway_restart import verify_restart
from verify_gateway_sessions import verify_sessions
from verify_gateway_traces import require, verify_report

SOURCE = Path(__file__).resolve().parents[1] / "tests/cmake/gateway_install_consumer"


def run_clients(build: Path, config: str, directory: Path, rounds: int, mode: str = "CR1") -> None:
    """Use the exact GW executable without extending its frozen CTest selection."""
    modes = {"CR1": (verify_client, "test_gateway_client.py"),
             "CR2": (verify_recovery, "test_gateway_recovery.py"),
             "CR3": (verify_sessions, "test_gateway_sessions.py"),
             "CR4": (verify_burst, "test_gateway_burst.py"),
             "CR5": (verify_restart, "test_gateway_restart.py")}
    require(mode in modes and rounds > 0, "invalid client run")
    diagnostics = mode in ("CR2", "CR3", "CR4", "CR5")
    check, script = modes[mode]
    directory.mkdir(parents=True, exist_ok=False)
    inventory = subprocess.check_output(["ctest", "--test-dir", str(build), "-C", config, "--show-only=json-v1"])
    (directory / "inventory.json").write_bytes(inventory)
    binary = Path(consumer_binary(directory / "inventory.json")).resolve(strict=True)
    digest = file_digest(binary)
    suite = ET.Element("testsuite", name=mode, tests=str(rounds), failures="0", errors="0", skipped="0")
    runs = []
    for i in range(1, rounds + 1):
        trace = directory / f"{i:03}.log"
        started = time.monotonic()
        # Native network diagnostics can use a non-UTF-8 Windows code page.
        errors = trace.with_suffix(".err")
        sink = errors.open("xb") if diagnostics else nullcontext(subprocess.STDOUT)
        with sink as stderr, trace.open("xb") as log, subprocess.Popen(
            [str(binary), "--" + mode.lower()], cwd=build, stdout=log, stderr=stderr
        ) as child:
            try:
                status = child.wait(timeout=30)
            except BaseException:
                child.kill()
                raise
        elapsed = time.monotonic() - started
        require(status == 0, f"{mode} process {child.pid} exited with {status}, see {trace}")
        text = trace.read_text(encoding="utf-8")
        check(text, child.pid)
        case = ET.SubElement(suite, "testcase", name=f"{mode.lower()}.tcp-client.{i:03}", status="run",
                             classname="gateway.client", time=f"{elapsed:.6f}")
        ET.SubElement(case, "system-out").text = text
        runs.append(dict(pid=child.pid, sha256=file_digest(trace)))
        if diagnostics:
            runs[-1]["stderr_sha256"] = file_digest(errors)
    require(file_digest(binary) == digest, f"{mode} binary changed during execution")
    ET.ElementTree(suite).write(directory / "junit.xml", encoding="utf-8", xml_declaration=True)
    summary = dict(mode=mode, config=config, binary_sha256=digest, rounds=rounds, runs=runs)
    (directory / "verified.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    controls = SOURCE.parents[1] / "ci" / script
    subprocess.run([sys.executable, str(controls), str(directory)], check=True)


def stage_consumer(destination: Path) -> None:
    """Keep the isolated build complete, including EXCLUDE_FROM_ALL sources."""
    destination.mkdir()
    for source in sorted(SOURCE.iterdir()):
        if source.name == "CMakeLists.txt" or source.suffix in (".cpp", ".h"):
            require(source.is_file() and not source.is_symlink(), f"invalid gateway source {source.name}")
            shutil.copyfile(source, destination / source.name)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--prefix", required=True, type=Path)
    parser.add_argument("--evidence-dir", required=True, type=Path)
    parser.add_argument("--config", choices=("Debug", "Release"), default="Release")
    parser.add_argument("--generator")
    parser.add_argument("--architecture")
    parser.add_argument("--client-rounds", type=int, default=1, help="independent CR1 processes")
    parser.add_argument("--recovery-rounds", type=int, default=1, help="independent CR2 processes")
    parser.add_argument("--session-rounds", type=int, default=1, help="independent CR3 processes")
    parser.add_argument("--burst-rounds", type=int, default=1, help="independent CR4 processes, two cycles each")
    parser.add_argument("--restart-rounds", type=int, default=1, help="independent CR5 gateway restarts")
    parser.add_argument("--linux-ci", action="store_true", help="use the bounded Linux CI build driver")
    args = parser.parse_args()
    if min(args.client_rounds, args.recovery_rounds, args.session_rounds, args.burst_rounds, args.restart_rounds) < 1:
        parser.error("client, recovery, session, burst and restart rounds must be positive")
    prefix = args.prefix.resolve(strict=True)
    configs = list(prefix.rglob("GameNetCoreConfig.cmake"))
    if len(configs) != 1 or not configs[0].resolve().is_relative_to(prefix):
        parser.error(f"expected one GameNetCoreConfig.cmake within {prefix}")
    evidence = args.evidence_dir.resolve()
    evidence.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="gateway-") as tmp:
        root = Path(tmp)
        src, build = root / "source", root / "gateway-build"
        stage_consumer(src)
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
        print("Gateway traces verified. Duplicate receipt, wrong generation, missing terminal "
              "and missing online checkpoint rejected.")
        run_clients(build, args.config, evidence / "client", args.client_rounds)
        run_clients(build, args.config, evidence / "recovery", args.recovery_rounds, "CR2")
        run_clients(build, args.config, evidence / "sessions", args.session_rounds, "CR3")
        run_clients(build, args.config, evidence / "burst", args.burst_rounds, "CR4")
        run_clients(build, args.config, evidence / "restart", args.restart_rounds, "CR5")
        if args.config == "Release":
            # Keep CTest's 23 isolated processes unchanged. Exercise the same
            # installed executable in a separate, explicitly short OL1 run.
            smoke = evidence / "online-smoke"
            driver = Path(__file__).resolve().with_name("run_gateway_endurance.py")
            subprocess.run([sys.executable, str(driver), "--build-dir", str(build),
                            "--evidence-dir", str(smoke), "--online-seconds", "3"], check=True)
            controls = SOURCE.parents[1] / "ci" / "test_gateway_online.py"
            subprocess.run([sys.executable, str(controls), str(smoke)], check=True)
            churn = evidence / "churn-smoke"
            subprocess.run([sys.executable, str(driver), "--build-dir", str(build),
                            "--evidence-dir", str(churn), "--churn-rounds", "2"], check=True)
            controls = SOURCE.parents[1] / "ci" / "test_gateway_churn.py"
            subprocess.run([sys.executable, str(controls), str(churn)], check=True)
            pressure = evidence / "pressure-smoke"
            subprocess.run([sys.executable, str(driver), "--build-dir", str(build),
                            "--evidence-dir", str(pressure), "--pressure-rounds", "1"], check=True)
            controls = SOURCE.parents[1] / "ci" / "test_gateway_pressure.py"
            subprocess.run([sys.executable, str(controls), str(pressure)], check=True)
            # Native OL4 runs require calibration. Check the fixed policy here
            # without counting a synthetic series as installed-process evidence.
            controls = SOURCE.parents[1] / "ci" / "test_gateway_resources.py"
            subprocess.run([sys.executable, str(controls)], check=True)
            controls = SOURCE.parents[1] / "ci" / "test_gateway_allocations.py"
            subprocess.run([sys.executable, str(controls)], check=True)


if __name__ == "__main__":
    main()
