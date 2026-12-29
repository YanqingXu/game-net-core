# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Reconcile the CR6 trace, native diagnostics and two monotonic timelines."""

from __future__ import annotations

import argparse
from collections import Counter
import json
from pathlib import Path
import re
from statistics import median
import xml.etree.ElementTree as ET

from run_gateway_client_endurance import manifest_digest, registration
from verify_gateway_client import consumer_binary
from verify_gateway_client_windows import Residents, case, expect, ledger, until
from verify_gateway_resources import check_growth, file_digest, process_samples
from verify_gateway_traces import TraceError, require


def trends(profile, name, values):
    # A single high residual fails regardless of block medians.
    size = profile["block_windows"]
    require(len(values) == 1 + 6*size, "incomplete resource history")
    baseline = values[0]
    cap = baseline + profile["allowance"][name]
    require(max(values[1:]) <= cap, f"{name} quiet peak {max(values[1:])} exceeds {cap}, baseline {baseline}")
    blocks = [median(values[i:i+size]) for i in range(1, len(values), size)]
    check_growth(profile, name, blocks)
    return blocks


def bounded_lines(stream, limit=512):
    while line := stream.readline(limit+1):
        require(len(line) <= limit and line.endswith(b"\n"), "oversize or truncated log record")
        yield line.removesuffix(b"\n").removesuffix(b"\r")


def identity(folder: Path, smoke: bool):
    rules = folder/"policy.json"
    profile = json.loads(rules.read_bytes())
    inventory = folder/"inventory.json"
    consumer_binary(inventory)
    sources = folder/"sources.json"
    files = json.loads(sources.read_bytes())
    require("tests/cmake/gateway_install_consumer/ClientEndurance.cpp" in files and
            "src/core/net/TcpClient.cc" in files and all(re.fullmatch("[0-9a-f]{64}", v) for v in files.values()),
            "invalid candidate manifest")
    digest = profile["binary_sha256"]
    manifest = folder/"application.xml"
    expected = registration(profile["system"], digest, smoke, profile["config"], file_digest(sources),
                            file_digest(inventory), "linux_mmap_threshold" in profile, "windows_affinity" in profile,
                            manifest_digest(manifest) if manifest.exists() else None, "stage_storage" in profile)
    require(re.fullmatch("[0-9a-f]{64}", digest) and profile == expected, "wrong registration or mode")
    measured = folder/"measured"
    run = json.loads((measured/"run.json").read_bytes())
    require(all(type(run[key]) is int and run[key] > 0 for key in ("pid", "begin_ns", "end_ns", "rounds")) and
            run["rounds"] == profile["windows"] and run["contract_sha256"] == file_digest(rules) and
            run["binary_sha256"] == digest, "wrong consumer or policy")
    require(profile["measured_s"]*10**9 < run["end_ns"]-run["begin_ns"] < profile["timeout_s"]*10**9,
            "invalid capture duration")
    for key, name in (("trace", "pressure.log"), ("stderr", "native.err"), ("samples", "samples.jsonl")):
        require(file_digest(measured/name) == run[key+"_sha256"], f"changed {key}")
    return profile, run


def storage_record(text, stage, enabled):
    if not enabled:
        require(not text, "unregistered stage storage")
        return None
    require(re.fullmatch(r" store=\d+(/\d+){7}", text), "missing stage settlement")
    fields = list(map(int, text[7:].split("/")))
    if not 1 <= stage <= 5:
        require(not any(fields), "allocation outside stage")
        return None
    calls, frees, requested, returned, peak, regions, mapped, released = fields
    require(calls == frees > 0 and requested == returned >= peak > 0 and
            calls <= requested <= calls * min(peak, 1 << 24) and
            0 < regions <= min(128, calls) and peak < mapped == released <= 64 << 20 and
            mapped % 65536 == 0 and regions * 65536 <= mapped, "unsettled or unbounded storage")
    require((stage == 4) == (peak >= (4 << 20)), "wrong bulk stage")
    return dict(calls=calls, requested=requested, peak=peak, regions=regions, mapped=mapped)


class Timeline:
    def __init__(self, config, samples, result):
        self.config = config
        self.samples = samples
        self.result = result
        self.ticket = 0
        self.start = self.previous = None
        self.quiet = {name: [[] for _ in range(config["ticks"])] for name in config["allowance"]}
        self.maximum_gap = self.maximum_skew = 0

    def take(self, rows, live=2):
        windows = self.config["system"] == "Windows"
        heap = r" heap=([1-9]\d*)/([1-9]\d*)" if windows else ""
        match = re.fullmatch(fr"cr6 sample={self.ticket} us=([1-9]\d*) live={live}" + heap + "(.*)", next(rows, ""))
        require(match, f"wrong boundary {self.ticket}")
        stage = (self.ticket - 1) % self.config["ticks"] + 1 if live and self.ticket else 0
        usage = storage_record(match.groups()[-1], stage, "stage_storage" in self.config)
        if usage:
            stats = self.result.setdefault("storage", dict(stages=0, calls=0, requested=0, peak=0, mapped=0, regions=0))
            stats["stages"] += 1
            for key in ("calls", "requested"):
                stats[key] += usage[key]
            for key in ("peak", "mapped", "regions"):
                stats[key] = max(stats[key], usage[key])
        snapshot = next(self.samples, None)
        require(snapshot is not None, "missing system sample")
        us, values = snapshot
        if windows:
            allocated, committed = int(match[2]), int(match[3])
            require(allocated <= committed <= self.config["caps"]["private"], "bad default heap counters")
            values["heap_allocated"] = allocated
        pair = (int(match[1]), us)
        if not self.ticket:
            self.start = pair
        else:
            gap = pair[0]-self.previous[0]
            require(0 < gap <= self.config["max_gap_ms"]*1000, f"stalled residents at {self.ticket}")
            self.maximum_gap = max(self.maximum_gap, gap)
            skew = abs((pair[0]-self.start[0])-(us-self.start[1]))
            require(skew <= self.config["clock_skew_ms"]*1000, "clock divergence")
            self.maximum_skew = max(self.maximum_skew, skew)
            if live and self.ticket > self.config["ticks"]:
                for key, series in self.quiet.items():
                    series[(self.ticket-1) % self.config["ticks"]].append(values[key])
        self.previous = pair
        self.ticket += 1
        return pair

    def finish(self):
        require(next(self.samples, None) is None, "extra sample")
        self.result.update(max_gap_us=self.maximum_gap, max_skew_us=self.maximum_skew)
        if self.config["smoke"]:
            return
        for name, positions in self.quiet.items():
            summaries = []
            for position, values in enumerate(positions, 1):
                row = dict(slot=position, baseline=values[0], minimum=min(values[1:]), maximum=max(values[1:]))
                try:
                    row["medians"] = trends(self.config, name, values)
                except TraceError as exc:
                    self.result["violations"].append(f"slot {position}: {exc}")
                summaries.append(row)
            self.result["quiet"][name] = summaries


def check_window(clocks, config):
    span = [clocks[-1][i]-clocks[0][i] for i in (0, 1)]
    require(config["window_ms"]*1000 <= span[0] <= config["max_window_ms"]*1000, "invalid window length")
    if not config["smoke"]:
        # Heartbeat 5 precedes 15 evenly paced exchanges. Do not count
        # a burst followed by an idle wait, or an idle wait and a burst.
        for axis in (0, 1):
            start, end = clocks[5][axis], clocks[-1][axis]
            step = (end-start)/15
            tolerance = config["clock_skew_ms"] * 2000
            require(step > tolerance, "no paced recovery interval")
            for i, pair in enumerate(clocks[6:], 1):
                require(abs(pair[axis] - (start+i*step)) <= tolerance, "heartbeat cadence drift")
    return span


def replay(rows, errors, series, profile, run):
    pid, ticks = run["pid"], profile["ticks"]
    result = dict(pid=pid, smoke=profile["smoke"], system=profile["system"], config=profile["config"],
                  source_sha256=profile["source_sha256"], binary_sha256=profile["binary_sha256"],
                  linux_mmap_threshold=profile.get("linux_mmap_threshold"),
                  windows_affinity=profile.get("windows_affinity"),
                  windows_manifest_sha256=profile.get("windows_manifest_sha256"), violations=[], quiet={},
                  os_peak={k: 0 for k in profile["caps"]}, max_delay_us=0, late_samples=0, windows=0, details=[])
    samples = process_samples(series, run, profile, result, per_round=ticks, min_threads=6)
    timeline = Timeline(profile, samples, result)
    expect(rows, f"cr6 start pid={pid} windows={run['rounds']}")
    residents = Residents(rows)
    previous = timeline.take(rows)
    measured = previous
    seen, totals = set(), Counter()
    seq = 0
    for window in range(1, run["rounds"]+1):
        clocks, counts, durations = [previous], Counter(), []
        for tick in range(1, ticks+1):
            if tick <= 5:
                duration, events = case(rows, errors, pid, window, tick, seen, profile, residents)
                durations.append(duration)
                counts.update(events)
            seq += 1
            expect(rows, f"cr6 pulse window={window} seq={seq}")
            lines, online = until(rows, "online ", 160)
            first, last = residents.batch(lines, online, seq)
            current = timeline.take(rows)
            if tick <= 5:
                require(current[0]-previous[0] >= duration+50_000, "case outside checkpoint interval")
            earliest = previous[0] + (duration+50_000 if tick <= 5 else 0)
            # The resident gateway epoch lies between entry and sample 0.
            require(earliest-timeline.start[0]-999 <= first*1000 <= last*1000 <= current[0],
                    "resident activity outside interval")
            clocks.append(current)
            previous = current
        span = check_window(clocks, profile)
        new = ledger(counts)
        warm = window <= profile["warmup"]
        if warm:
            measured = previous
        else:
            totals.update(new)
            result["windows"] += 1
        result["details"].append(dict(window=window, warmup=warm, elapsed_us=span, case_us=durations,
                                      resident_receipts=2*ticks, **new))
    result["elapsed_us"] = [previous[i]-measured[i] for i in (0, 1)]
    require(min(result["elapsed_us"]) >= profile["measured_s"]*1_000_000, "shortened measured interval")
    residents.finish(rows, seq)
    timeline.take(rows, live=0)
    expect(rows, f"cr6 finished pid={pid} pulses={seq}")
    require(next(rows, None) is None and next(errors, None) is None, "extra work after exit")
    timeline.finish()
    totals["resident_receipts"] = 2*ticks*result["windows"]
    result["totals"] = dict(totals)
    return result


def evaluate(directory: Path, smoke: bool = False, run_sha256: str | None = None) -> dict:
    digest = file_digest(directory/"measured/run.json")
    require(run_sha256 is None or run_sha256 == digest, "run manifest changed after capture")
    profile, run = identity(directory, smoke)
    measured = directory/"measured"
    with (measured/"pressure.log").open("rb") as log, (measured/"native.err").open("rb") as err, \
            (measured/"samples.jsonl").open("rb") as samples:
        rows = (line.decode("utf-8") for line in bounded_lines(log))
        result = replay(rows, bounded_lines(err), bounded_lines(samples), profile, run)
    result["run_sha256"] = digest
    result["passed"] = not result["violations"] and not result["late_samples"]
    return result


def verify(directory: Path, smoke: bool = False, run_sha256: str | None = None) -> dict:
    result = evaluate(directory, smoke, run_sha256)
    require(result["passed"], str(result["violations"]))
    return result


def report(directory: Path, result: dict):
    # Failed growth evidence remains reportable, without a successful exit.
    label = "mmap-131072" if result["linux_mmap_threshold"] else "default"
    if result["windows_affinity"]:
        label = "cpu-0-2"
    if result["windows_manifest_sha256"]:
        label = "segment-manifest"
    if "storage" in result:
        label = "stage-storage"
    suite = ET.Element("testsuite", name=f"CR6.{result['system']}.{result['config']}.{label}", tests=str(len(result["details"])+1),
                       failures=str(int(bool(result["violations"]))), errors="0", skipped="0")
    for item in result["details"]:
        case_ = ET.SubElement(suite, "testcase", name=f"cr6.window.{item['window']:03}", status="run",
                              time=f"{item['elapsed_us'][1]/1e6:.6f}")
        ET.SubElement(case_, "system-out").text = json.dumps(item)
    gate = ET.SubElement(suite, "testcase", name="cr6.resources", status="run")
    if result["violations"]:
        ET.SubElement(gate, "failure").text = "\n".join(result["violations"])
    ET.ElementTree(suite).write(directory/"junit.xml", encoding="utf-8", xml_declaration=True)
    (directory/"verdict.json").write_text(json.dumps(result, indent=2), encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--evidence-dir", type=Path, required=True)
    parser.add_argument("--smoke", action="store_true")
    parser.add_argument("--run-sha256", help="independently retained SHA-256 of measured/run.json")
    args = parser.parse_args()
    result = evaluate(args.evidence_dir, args.smoke, args.run_sha256)
    report(args.evidence_dir, result)
    print("CR6", result["system"], "mmap", result["linux_mmap_threshold"], result["windows"],
          result["elapsed_us"], result["totals"])
    require(result["passed"], str(result["violations"]))
