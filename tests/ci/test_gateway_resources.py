# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Check OL4 policy boundaries and optionally mutate a real run in a scratch directory."""

from __future__ import annotations

import argparse
from copy import deepcopy
import json
from pathlib import Path
import re
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from verify_gateway_resources import (MIB, PHASES, check_series, file_digest, policy, process_samples, read,
                                      replay, replay_capture, summary, verify_evidence, violations)
from verify_gateway_traces import TraceError, require


def reject(reason: str, operation, *args) -> None:
    try:
        operation(*args)
    except TraceError as error:
        require(reason in str(error), f"wrong rejection for {reason}: {error}")
    else:
        raise TraceError(f"accepted invalid {reason}")


def test_policy() -> None:
    windows = policy("Windows", 3, "a"*64)
    linux = policy("Linux", 5, "b"*64)
    reject("window count", policy, "Linux", 2, "a"*64)
    check_series(windows, "private", [MIB, 13*MIB, MIB, MIB], MIB)
    check_series(linux, "rss", [MIB, MIB+4096, MIB+8192, MIB+12288], MIB)
    check_series(windows, "handles", [90, 91, 90, 91, 90], 90)
    reject("sustained growth", check_series, windows, "handles", [90, 91, 92, 93], 90)
    reject("sustained growth", check_series, windows, "working_set", [1, 2, 3, 65537], 1)
    reject("sustained growth", check_series, linux, "rss", [MIB, MIB+1, MIB+1, 2*MIB, 2*MIB], MIB)
    reject("quiet ceiling", check_series, linux, "fds", [16, 16, 17, 16], 16)
    reject("quiet ceiling", check_series, windows, "threads", [8, 11, 8, 8], 10)
    reject("quiet ceiling", check_series, windows, "private", [2*MIB]*3+[14*MIB], MIB)
    # An isolated growth trend must survive pooling with four stable phases.
    baseline = dict(fds=16, threads=5, rss=MIB, slots=65)
    quiet = {phase: [baseline.copy() for _ in range(7)] for phase in PHASES}
    frozen = dict(calibration=dict(end_ns=10, pid=123), baseline=dict.fromkeys(PHASES, baseline))
    observed = dict(begin_ns=11, pid=124, rounds=7, max_slots=65, quiet=quiet)
    require(not violations(linux, frozen, observed), "constant baseline rejected")
    for i in range(4):
        quiet["expiry"][i+3]["rss"] += i*32768
    quiet["cast"][3]["fds"] += 1
    failures = violations(linux, frozen, observed)
    require(len(failures) == 2 and failures[0].startswith("cast fds quiet ceiling") and
            failures[1].startswith("expiry rss sustained growth"), "masked phase or late growth")

    def validate(changed: list, rounds: int = 0) -> None:
        run = dict(begin_ns=1, end_ns=400_000_000, rounds=rounds, pid=123)
        stats = dict(os_peak=dict.fromkeys(linux["caps"], 0), max_delay_us=0)
        list(process_samples(map(json.dumps, changed), run, linux, stats))

    rows = [dict(seq=i, us=us, pid=123, ticket=t, values=dict(fds=16, threads=5, rss=MIB))
            for i, (t, us) in enumerate(((0, 1), (-1, 250001), (1, 390000)))]
    validate(rows)
    # Ticket 10 is the last quiet sample in one round. Only drain may lose workers.
    fewer = dict(rows[0]["values"], threads=1)
    online = [dict(rows[0], seq=i, ticket=i, us=i+1) for i in range(10)]
    online += [dict(rows[1], seq=10), dict(rows[2], seq=11, ticket=10, us=300001),
               dict(rows[2], seq=12, ticket=11, values=fewer)]
    validate(online, 1)
    online[10]["values"] = fewer
    reject("missing gateway threads", validate, online, 1)
    validate([rows[0], dict(rows[1], values=fewer), dict(rows[2], values=fewer)])
    reject("incorrect sample sequence", validate, rows[:1]+rows[2:])
    reject("late periodic", validate, [rows[0], dict(rows[1], us=375002), rows[2]])
    reject("missing periodic", validate, [rows[0], dict(rows[2], seq=1)])
    reject("missing periodic", validate, [rows[0], dict(rows[2], seq=1, us=250002)])
    reject("duplicate checkpoint", validate, rows[:2]+[dict(rows[2], ticket=0)])
    reject("PID", validate, [dict(rows[0], pid=124)]+rows[1:])
    reject("incomplete native", validate, [dict(rows[0], values={})]+rows[1:])
    reject("invalid rss", validate, [dict(rows[0], values=dict(rows[0]["values"], rss=129*MIB))]+rows[1:])
    reject("incomplete process", validate, rows[:-1])
    print("OL4 policy, cadence and counter controls passed")


def verify_controls(directory: Path) -> None:
    result = verify_evidence(directory)
    profile = read(directory/"policy.json")
    contract = directory/"baseline.json"
    frozen = read(contract)
    measured = deepcopy(result["measured"])
    measured["quiet"]["count"][-1]["slots"] += 1
    reject("capacity growth", summary, profile, frozen, measured, file_digest(contract))
    measured = deepcopy(result["measured"])
    measured["begin_ns"] = frozen["calibration"]["begin_ns"]
    reject("inconsistent OL4", summary, profile, frozen, measured, file_digest(contract))
    original = directory/"measured"
    run = read(original/"run.json")
    # Regenerate the local file digest to reach semantic checks. Keep the
    # original native stream, baseline, and installed-consumer evidence intact.
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        for name in ("start.json", "policy.json"):
            (folder/name).write_bytes((directory/name).read_bytes())
        (folder/"calibration").mkdir()
        for name in ("run.json", "pressure.log", "samples.jsonl"):
            (folder/"calibration"/name).write_bytes((directory/"calibration"/name).read_bytes())
        (folder/"baseline.json").write_text("{}", encoding="utf-8")
        reject("changed calibration", replay_capture, folder)
        (folder/"policy.json").write_text(json.dumps(dict(profile, jitter_ms=999)), encoding="utf-8")
        reject("unregistered", replay_capture, folder)
        log, samples = folder/"pressure.log", folder/"samples.jsonl"
        source = (original/log.name).read_text(encoding="utf-8")
        samples.write_bytes((original/samples.name).read_bytes())
        args = folder, profile, contract, run["rounds"]

        def mutate(pattern: str, replacement: str, reason: str) -> None:
            bad = re.sub(pattern, replacement, source, count=1, flags=re.MULTILINE)
            require(source != bad, f"inactive control for {reason}")
            log.write_bytes(bad.encode())
            run["trace_sha256"] = file_digest(log)
            (folder/"run.json").write_text(json.dumps(run), encoding="utf-8")
            reject(reason, replay, *args)

        mutate(r"^ol4 sample=2 .+\n", "", "missing boundary")
        mutate("sample=2 point=quiet", "sample=1 point=quiet", "unexpected checkpoint")
        mutate("queue=4/32/5", "queue=4/32/4", "wrong queue")
        mutate("cast=1/16", "cast=0/0", "wrong reservations")
        mutate("output=0/0/0/0", "output=0/0/0/1", "output not reclaimed")
        mutate("input=0/0/0/0", "input=0/0/0/1", "timer residual")
        mutate("observer=2/0/0/", "observer=2/1/0/", "observer retention")
        mutate("phase=10/10/1/", "phase=11/10/1/", "phase peaks")
        mutate("queuePeak=4/64", "queuePeak=4/65", "invalid queuePeak")
        if profile["system"] == "Windows":
            mutate(r" heap=\d+/\d+", " heap=2/1", "invalid heap counters")
        # OL4 strips sample tickets before delegating to the OL3 ledger.
        mutate(r"^(handler .+ request=5 .+\n)([\s\S]*?)(^output .+ request=5 .+\n)",
               r"\2\3\1", "command order")
        mutate(r"^(ol3 phase=slow00000001\n)([\s\S]*?)(^ol3 reclaimed=1 .+\n)",
               r"\1\3\2", "reclamation order")
        mutate("ol3 phase=count00000001", "ol3 phase=count1", "missing phase")
        mutate("ol3 finished pid=", "ol3 finished pid=9", "incorrect pressure drain")
        samples.write_bytes(b"")
        reject("digest mismatch", replay, *args)
    print("OL4 installed-consumer evidence controls passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", nargs="?", type=Path)
    args = parser.parse_args()
    test_policy()
    if args.directory:
        verify_controls(args.directory)
