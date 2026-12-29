# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Replay OL4 samples together with the original OL3 wire and lifecycle proof."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import re

from verify_gateway_online import file_digest, verified_identity
from verify_gateway_pressure import CONNECTION, HIGH, LOOP, PHASES, verify_pressure_run
from verify_gateway_traces import TraceError, require

MIB = 1 << 20
MEMORY = {"rss", "private", "working_set", "heap_allocated"}
LIMITS = dict(queuePeak=[4, 64], castPeak=[2, 24, 4, 48],
              outputPeak=[CONNECTION, LOOP, 2*LOOP, 4*LOOP])
# Live clients, sessions, unfinished commands, owner-side buffered bytes,
# transport witnesses, temporary sessions, broadcast witnesses, weak refs.
PHASE_LIMITS = dict(start=[2, 2, 0, 0, 2, 0, 0, 4], slow=[3, 3, 1, 72, 3, 1, 1, 7],
                    count=[4, 4, 5, 72, 5, 3, 1, 13], bytes=[4, 4, 3, 72, 5, 3, 1, 13],
                    cast=[2, 2, 1, 72, 2, 0, 2, 4], expiry=[10, 10, 1, 72, 11, 9, 1, 31])
LOAD = dict(slow=[3, 1, 0], count=[4, 2, 0], bytes=[4, 2, 0], cast=[2, 0, 2], expiry=[10, 8, 0])
ANCHORS = ("slow transport=", "ol3 full=count ", "ol3 full=bytes ", "ol3 rollback=", "ol3 cohort=")


def policy(system: str, windows: int, digest: str) -> dict:
    require(system in ("Windows", "Linux") and type(windows) is int and 3 <= windows <= 99_999_997,
            "unsupported OL4 platform or window count")
    if system == "Windows":
        caps = dict(handles=512, threads=32, private=128*MIB, working_set=160*MIB)
        allowance = dict(handles=4, threads=2, private=12*MIB, working_set=16*MIB,
                         heap_allocated=MIB)
    else:
        caps = dict(fds=192, threads=16, rss=128*MIB)
        allowance = dict(fds=0, threads=0, rss=12*MIB)
    return dict(version=2, system=system, build="Release", binary_sha256=digest, windows=windows,
                warmup=2, period_ms=250, jitter_ms=125, caps=caps, allowance=allowance,
                strict_transitions=3, strict_bytes=65536, plateau_transitions=4, plateau_bytes=MIB,
                limits=LIMITS, phase_limits=PHASE_LIMITS, max_slots=80)


def check_series(profile: dict, name: str, values: list[int], baseline: int) -> None:
    """First value is the last in-process warm-up for this same phase."""
    cap = min(baseline, values[0]) + profile["allowance"][name]
    require(max(values) <= cap, f"{name} quiet ceiling {cap} exceeded: {values}")
    check_growth(profile, name, values)


def check_growth(profile: dict, name: str, values: list) -> None:
    for key, strict in (("strict", True), ("plateau", False)):
        steps = profile[key + "_transitions"]
        threshold = profile[key + "_bytes"] if name in MEMORY else (1 if strict else 2)
        for i in range(len(values)-steps):
            span = values[i:i+steps+1]
            rises = [b-a for a, b in zip(span, span[1:])]
            rising = min(rises) > 0 if strict else min(rises) >= 0 and sum(x > 0 for x in rises) >= 2
            if rising:
                require(span[-1]-span[0] < threshold, f"{name} sustained growth: {span}")


def bounded(values: list, ceilings: list) -> bool:
    return len(values) == len(ceilings) and all(0 <= x <= y for x, y in zip(values, ceilings))


def logical(record: str, phase: str, held: bool, peaks: dict, profile: dict) -> int:
    data = {}
    for item in record.split():
        name, _, raw = item.partition("=")
        require(name not in data and re.fullmatch(r"\d+(?:/\d+)*", raw), "invalid resource field")
        data[name] = [int(x) for x in raw.split("/")]
    require(set(data) == {"live", "input", "queue", "cast", "output", "observer", "phase", *LIMITS},
            "missing resource counters")
    require(data["input"] == [0]*4, "framing, pending input or timer residual")
    live = dict(slow=3, count=3, bytes=3, cast=2, expiry=10)[phase] if held else 2
    extra = int(held and phase in ("bytes", "count"))
    require(data["live"][:2] == [live]*2 and len(data["live"]) == 3 and
            live <= data["live"][2] <= live+extra, "incorrect live resources")
    queue = dict(count=[4, 32, 5], bytes=[2, 64, 3]).get(phase) if held else None
    require(data["queue"] == (queue or [0]*3), "wrong queue or outstanding work")
    require(data["cast"] == ([1, 16] if held and phase == "cast" else [0, 0]), "wrong reservations")
    require(bounded(data["output"], data["outputPeak"]) and (held or not any(data["output"])),
            "output not reclaimed or out of range")
    if held and phase == "slow":
        require(min(data["output"]) >= HIGH, "missing slow output")
    obs = data["observer"]
    expected = LOAD[phase] if held else [2, 0, 0]
    require(len(obs) == 7 and obs[:3] == expected and obs[4] == obs[0] and
            2*obs[0]+obs[1]+obs[4] <= obs[3] <= profile["max_slots"], "observer retention")
    require(obs[5:] == ([0, 0] if phase == "start" or (held and not peaks["castPeak"][0]) else [2, 2]),
            "observer history")
    limits = PHASE_LIMITS[phase]
    current = [live, live, data["queue"][2], 0, *expected, 2*obs[0]+obs[1]]
    water = data["phase"]
    require(bounded(current, water) and bounded(water, limits), "phase peaks out of range")
    if not held:
        require(water[:3]+water[4:] == limits[:3]+limits[4:], "incomplete phase high water")
    require(bounded(data["queue"][:2], data["queuePeak"]) and
            bounded(data["cast"], data["castPeak"][2:]), "invalid peak accounting")
    for key, cap in LIMITS.items():
        # The largest *live* connection may leave. Other scope peaks are cumulative.
        begin = int(key == "outputPeak")
        require(bounded(data[key], cap) and bounded(peaks[key][begin:], data[key][begin:]),
                f"invalid {key}")
    for key in peaks:
        peaks[key] = [max(a, b) for a, b in zip(peaks[key], data[key])]
    return obs[3]


def process_samples(rows, run: dict, profile: dict, stats: dict, *, per_round=10, min_threads=5):
    period = profile["period_ms"]*1000
    jitter = profile["jitter_ms"]*1000
    start = last = periodic = ticket = 0
    end = run["rounds"]*per_round+1
    for seq, row in enumerate(rows):
        sample = json.loads(row)
        if profile.get("schema") == "CR6":
            require(("affinity" in sample) == ("windows_affinity" in profile) and
                    sample.get("affinity") == profile.get("windows_affinity"), "unexpected process affinity")
        require(all(type(sample[key]) is int for key in ("seq", "pid", "ticket", "us")) and
                (sample["seq"], sample["pid"]) == (seq, run["pid"]), "incorrect sample sequence or PID")
        us, values = sample["us"], sample["values"]
        require(last < us and us*1000 <= run["end_ns"]-run["begin_ns"] and ticket <= end,
                "invalid process sample time")
        last = us
        require(values.keys() == profile["caps"].keys(), "incomplete native counters")
        for name, limit in profile["caps"].items():
            value = values[name]
            require(type(value) is int and 0 < value <= limit, f"invalid {name} sample {seq}")
            stats["os_peak"][name] = max(stats["os_peak"][name], value)
        # ticket is the next checkpoint. Only after the last quiet sample
        # has been acknowledged can the loops exit during drain.
        if ticket < end:
            require(values["threads"] >= min_threads, "missing gateway threads")
        if sample["ticket"] == -1:
            periodic += 1
            delay = us-start-periodic*period
            if ticket and delay > jitter and profile.get("schema") == "CR6":
                # Retain the failed run's complete window ledger. No sample
                # is rescheduled, omitted or allowed to count as on time.
                if not stats["late_samples"]:
                    stats["violations"].append(f"late periodic sample {seq}: {delay} us exceeds {jitter} us")
                stats["late_samples"] += 1
            else:
                require(ticket and 0 <= delay <= jitter, f"missing or late periodic sample {seq}")
            stats["max_delay_us"] = max(stats["max_delay_us"], delay)
            continue
        require(sample["ticket"] == ticket, "missing or duplicate checkpoint")
        if not ticket:
            start = us
        require(us-start < (periodic+1)*period, "missing periodic samples")
        ticket += 1
        yield us, values
    require(ticket == end+1 and periodic, "incomplete process samples")
    stats.update(samples=ticket+periodic, periodic=periodic)


def checkpoints(trace, samples, profile: dict, stats: dict, rounds: int):
    """Pair native samples with the first held limit and the settled ledger."""
    pending = phase = None
    index = last_ms = 0
    final = rounds*10+1
    for line in trace:
        if not line.startswith("ol4 "):
            require(pending is None and index <= final, "missing boundary observation")
            if line.startswith("ol3 phase="):
                phase = PHASES[((index-1)//2) % len(PHASES)]
            if line.startswith("ol ready"):
                pending = "start"
            elif index % 2 and line.startswith(ANCHORS):
                require(phase and line.startswith(ANCHORS[PHASES.index(phase)]), "incorrect pressure anchor")
                pending = "load"
            elif phase and line.startswith("online live="):
                pending = "quiet"
            elif line.startswith("ol3 finished "):
                pending = "end"
            yield line
            continue
        row = re.fullmatch(r"ol4 sample=(\d+) point=(\w+) ms=(\d+)(.*)", line.rstrip("\r\n"))
        expected = "start" if not index else "end" if index == final else "load" if index % 2 else "quiet"
        require(row and int(row[1]) == index and row[2] == expected == pending, "unexpected checkpoint")
        native = next(samples, None)
        require(native is not None, "missing system measurement")
        us, values = native
        ms = int(row[3])
        if not index:
            skew = us-ms*1000
        require(ms >= last_ms and abs(us-ms*1000-skew) <= profile["jitter_ms"]*1000,
                "child and sampler times disagree")
        if expected == "end":
            require(not row[4], "unexpected terminal counters")
            stats["drained"] = values
        else:
            record = row[4]
            if expected == "quiet" and profile["system"] == "Windows":
                record, _, heap = record.partition(" heap=")
                match = re.fullmatch(r"(\d+)/(\d+)", heap)
                require(match is not None, "missing heap observation")
                allocated, committed = map(int, match.groups())
                require(0 < allocated <= committed <= profile["caps"]["private"], "invalid heap counters")
                values.update(heap_allocated=allocated, heap_committed=committed)
            slots = logical(record, phase or "start", expected == "load", stats["peaks"], profile)
            stats["max_slots"] = max(stats["max_slots"], slots)
            if expected == "quiet":
                stats["quiet"][phase].append(dict(values, slots=slots))
                phase = None
            elif expected == "start":
                stats["start"] = values
        pending = None
        last_ms = ms
        index += 1
    require(index == final+1 and next(samples, None) is None, "missing or extra samples")


def read(path: Path) -> dict:
    return json.loads(path.read_bytes())


def replay(folder: Path, profile: dict, contract: Path, rounds: int) -> dict:
    run = read(folder/"run.json")
    trace, series = folder/"pressure.log", folder/"samples.jsonl"
    require(type(run["rounds"]) is int and run["rounds"] == rounds and
            run["binary_sha256"] == profile["binary_sha256"] and
            run["contract_sha256"] == file_digest(contract) and
            run["trace_sha256"] == file_digest(trace) and run["samples_sha256"] == file_digest(series),
            "resource identity or digest mismatch")
    require(type(run["begin_ns"]) is type(run["end_ns"]) is int and 0 < run["begin_ns"] < run["end_ns"],
            "invalid monotonic interval")
    stats = dict(run, os_peak=dict.fromkeys(profile["caps"], 0), max_slots=0, max_delay_us=0,
                 peaks={key: [0]*len(v) for key, v in dict(LIMITS, phase=PHASE_LIMITS["start"]).items()},
                 quiet={p: [] for p in PHASES})
    with trace.open(encoding="utf-8") as log, series.open(encoding="ascii") as rows:
        samples = process_samples(rows, run, profile, stats)
        events = checkpoints(log, samples, profile, stats, rounds)
        stats["workload"] = verify_pressure_run(events, rounds, run["pid"], uniform=True)
    require(all(len(points) == rounds for points in stats["quiet"].values()), "missing quiet points")
    peaks = stats["peaks"]
    require(peaks["queuePeak"] == [4, 64] and peaks["castPeak"][:2] == [2, 23] and
            bounded(peaks["castPeak"][:2], peaks["castPeak"][2:]) and
            min(peaks["outputPeak"]) >= HIGH, "missing pressure maxima")
    return stats


def registration(profile: dict, calibration: dict, digest: str) -> dict:
    require(calibration["rounds"] == profile["warmup"], "incomplete calibration")
    return dict(policy_sha256=digest, calibration=calibration,
                baseline={p: rows[-1] for p, rows in calibration["quiet"].items()})


def violations(profile: dict, frozen: dict, measured: dict) -> list[str]:
    """Report the first violation of each phase/metric, even if another failed."""
    cal = frozen["calibration"]
    require(measured["begin_ns"] > cal["end_ns"] and measured["pid"] != cal["pid"] and
            measured["rounds"] == profile["windows"] + profile["warmup"], "inconsistent OL4 run")
    errors = []
    for p, rows in measured["quiet"].items():
        baseline = frozen["baseline"][p]
        steady = rows[profile["warmup"]-1:]
        if any(row["slots"] != baseline["slots"] or row["slots"] != measured["max_slots"] for row in steady):
            errors.append(f"{p} observer capacity growth")
        for key in profile["allowance"]:
            try:
                check_series(profile, key, [row[key] for row in steady], baseline[key])
            except TraceError as error:
                errors.append(f"{p} {error}")
    return errors


def summary(profile: dict, frozen: dict, measured: dict, digest: str) -> dict:
    errors = violations(profile, frozen, measured)
    require(not errors, "\n".join(errors))
    return dict(mode="OL4", pid=measured["pid"], system=profile["system"], windows=profile["windows"],
                process_seconds=(measured["end_ns"]-measured["begin_ns"])/1e9,
                baseline_sha256=digest, measured=measured)


def replay_capture(directory: Path) -> tuple[dict, dict, dict]:
    """A completed capture may lack verified.json when the trend gate rejected it."""
    rules, contract = directory/"policy.json", directory/"baseline.json"
    saved = read(rules)
    profile = policy(saved["system"], saved["windows"], read(directory/"start.json")["binary_sha256"])
    require(saved == profile, "unregistered OL4 policy")
    cal = replay(directory/"calibration", profile, rules, profile["warmup"])
    frozen = registration(profile, cal, file_digest(rules))
    require(read(contract) == frozen, "changed calibration or baseline")
    observed = replay(directory/"measured", profile, contract, profile["warmup"]+profile["windows"])
    return profile, frozen, observed


def verify_evidence(directory: Path) -> dict:
    profile, frozen, observed = replay_capture(directory)
    expected = summary(profile, frozen, observed, file_digest(directory/"baseline.json"))
    result = verified_identity(directory)
    require(all(result[key] == value for key, value in expected.items()), "incorrect OL4 result")
    require((observed["end_ns"]-frozen["calibration"]["begin_ns"])/1e9 <= result["wall_seconds"]+0.001,
            "invalid total duration")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--evidence-dir", type=Path, required=True)
    try:
        proof = verify_evidence(parser.parse_args().evidence_dir)
    except TraceError as error:
        parser.exit(1, f"OL4 rejected\n{error}\n")
    print(f"verified OL4 {proof['system']}, {proof['windows']} windows, {proof['measured']['samples']} samples")
