# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Bind the two measured CR6 runs to the same sources and each backend's short suite."""

from __future__ import annotations

import argparse
import hashlib
import json
import math
from pathlib import Path
import xml.etree.ElementTree as ET

from verify_gateway_burst import verify_burst_evidence
from verify_gateway_client import consumer_binary, verify_evidence
from verify_gateway_client_endurance import evaluate
from verify_gateway_recovery import verify_recovery_evidence
from verify_gateway_restart import verify_restart_evidence
from verify_gateway_sessions import verify_session_evidence
from verify_gateway_traces import SCENARIOS, require, verify_report


def short_suite(directory: Path, digest: str, executable: str) -> dict:
    gw = directory/"gw50"
    start = json.loads((gw/"start.json").read_bytes())
    result = json.loads((gw/"verified.json").read_bytes())
    require(consumer_binary(gw/"inventory.json") == executable and
            start["binary_sha256"] == digest and all(result[k] == start[k] for k in
            ("binary_sha256", "scenarios", "started_unix")), "different GW executable or identity")
    require(result["rounds"] == 50 and result["cases"] == 50*len(SCENARIOS) and
            set(result["scenarios"]) == SCENARIOS and len(result["scenarios"]) == len(SCENARIOS) and
            0 < result["wall_seconds"] and math.isfinite(result["wall_seconds"]), "incomplete GW rounds")
    reports = sorted(gw.glob("round-*.xml"))
    require(len(reports) == 50, "missing GW round")
    seen = set()
    for number, report in enumerate(reports, 1):
        require(report.name == f"round-{number:03}.xml", "GW round number")
        verify_report(report)
        root = ET.parse(report).getroot()
        require(root.get("disabled", "0") == "0", "disabled GW tests")
        # CTest timestamps, case order, XML formatting and line endings
        # cannot turn a replayed payload into an independent process.
        payload = sorted((case.attrib["name"], (case.findtext("system-out") or "").strip().splitlines())
                         for case in root.findall(".//testcase"))
        key = hashlib.sha256(json.dumps(payload).encode()).digest()
        require(key not in seen, "duplicate GW payload")
        seen.add(key)
    counts = {"GW": result["cases"]}
    for stage, (name, replay) in enumerate((
        ("client", verify_evidence), ("recovery", verify_recovery_evidence), ("sessions", verify_session_evidence),
        ("burst", verify_burst_evidence), ("restart", verify_restart_evidence)
    ), 1):
        folder = directory/"short"/name
        cr = replay(folder)
        require(consumer_binary(folder/"inventory.json") == executable and cr["binary_sha256"] == digest,
                f"CR{stage} binary mismatch")
        require(cr["config"] == "Release" and cr["rounds"] == 50, f"CR{stage} short round count")
        counts[f"CR{stage}"] = cr["rounds"]
    return counts


def inspect_candidate(system: str, capture: Path, suite: Path, run_digest: str, launch_exit: int) -> dict:
    result = evaluate(capture, run_sha256=run_digest)
    require(result["system"] == system and result["config"] == "Release" and result["windows"] == 60,
            "wrong formal platform or workload")
    short = short_suite(suite, result["binary_sha256"], consumer_binary(capture/"inventory.json"))
    require("storage" not in result or result["storage"]["stages"] == 310, "incomplete storage evidence")
    return dict(short=short, launch_exit=launch_exit, passed=result["passed"] and launch_exit == 0,
                **({"storage": result["storage"]} if "storage" in result else {}),
                **{key: result[key] for key in (
        "source_sha256", "binary_sha256", "run_sha256", "linux_mmap_threshold", "windows_affinity",
        "windows_manifest_sha256", "pid", "violations", "late_samples",
        "windows", "elapsed_us", "totals", "samples", "max_gap_us", "max_delay_us")})


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for platform in ("windows", "linux"):
        parser.add_argument("--"+platform, type=Path, required=True, help="measured capture directory")
        parser.add_argument("--"+platform+"-suite", type=Path, required=True, help="directory with gw50 and short")
        parser.add_argument("--"+platform+"-sha256", required=True, help="archived original measured/run.json digest")
        parser.add_argument("--"+platform+"-exit", type=int, required=True, help="recorded outer capture exit code")
    args = parser.parse_args()
    windows = inspect_candidate("Windows", args.windows, args.windows_suite, args.windows_sha256, args.windows_exit)
    linux = inspect_candidate("Linux", args.linux, args.linux_suite, args.linux_sha256, args.linux_exit)
    require(windows["source_sha256"] == linux["source_sha256"], "different source candidates")
    require(("storage" in windows) == ("storage" in linux), "different recovery storage policies")
    print(json.dumps({"Windows": windows, "Linux": linux}, indent=2))
    if not (windows["passed"] and linux["passed"]):
        parser.exit(1, "CR6 rejected. Inspect each platform's violations and launch_exit.\n")
