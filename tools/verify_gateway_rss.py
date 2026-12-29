# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""CR6.3 only. A Linux diagnostic observation never qualifies a CR6 run."""

import argparse
from collections import Counter
import json
from pathlib import Path
import re

from verify_gateway_client_endurance import bounded_lines, storage_record
from verify_gateway_client_windows import Residents, case, expect, ledger, until
from verify_gateway_online import file_digest
from verify_gateway_traces import require

# libtsan2 14.2, x86-64 Mapping48AddressSpace. A VMA can straddle
# the internal split. Never apportion its RSS using virtual sizes.
BEGIN, END = 16 << 40, 56 << 40
POINTS = ("wave1", "drained1", "wave2", "drained2", "held")
TAGS = ("t0", "t1", "t2", "t3", *POINTS, "t4", "t5", "t6", "t7")
CATEGORIES = ("stage", "shadow_meta", "other")


def region(start, end, name, tsan):
    require(0 <= start < end and start % 4096 == end % 4096 == 0, "bad VMA")
    named = name == "[anon:cr63-stage]"
    if tsan and start < END and BEGIN < end:
        require(BEGIN <= start < end <= END and not named, "incompatible shadow layout")
        return "shadow_meta"
    return "stage" if named else "other"


def check_series(rows, pid, tsan, mapped):
    require([x["tag"] for x in rows if x["tag"] != "poll"] == list(TAGS), "diagnostic boundaries")
    anchors = {}
    previous = extent = 0
    for n, x in enumerate(rows):
        tag = x["tag"]
        require(x["pid"] == pid and x["seq"] == n and previous < x["us"] <= x["end"] < 90_000_000,
                "sampling order")
        if tag == "poll":
            require("t3" in anchors and "held" not in anchors and x["us"]-previous >= 8000,
                    "poll outside CR4 or before timeout")
        else:
            anchors[tag] = x
        previous = x["end"]
        for k in (*CATEGORIES, "rss", "mapped", "coverage"):
            require(type(x[k]) is int and x[k] >= 0 and not x[k] % 4096, "bad page accounting")
        require(x["other"] and x["rss"] == sum(x[k] for k in CATEGORIES), "RSS decomposition")
        require(x["coverage"] == (END-BEGIN if tsan else 0) and
                (0 < x["shadow_meta"] <= END-BEGIN if tsan else not x["shadow_meta"]), "runtime mapping")
        require(x["stage"] <= x["mapped"] <= mapped and x["mapped"] % 65536 == 0, "stage RSS or extent")
        if tag.startswith("t"):
            require(not x["mapped"], "stage survived release")
        else:
            require(x["mapped"] >= extent, "mappings retired early")
            extent = x["mapped"]
            if tag in POINTS:
                require(x["stage"] >= 4 << 20, "missing slow-frame residency")
    require(anchors["held"]["mapped"] == mapped and anchors["held"]["stage"] > 0, "wrong mapping settlement")
    for a, b in zip(("t3", *POINTS[:-2]), POINTS[:-1], strict=True):
        require(anchors[b]["seq"] > anchors[a]["seq"]+1, "missing dense observations")
    for n in range(1, 7):
        last = anchors["held" if n == 4 else f"t{n-1}"]
        require(anchors[f"t{n}"]["us"]-last["end"] >= (100000 if n == 6 else 50000),
                "shortened interval after handshake")
    return anchors


def trace(rows, errors, pid, tsan):
    expect(rows, f"cr63 pid={pid} tsan={int(tsan)}")
    expect(rows, f"cr6 start pid={pid} windows=1")
    residents = Residents(rows)
    counts, seen, clocks = Counter(), set(), []
    stage = None
    for n in range(8):
        duration = 0
        if 1 <= n <= 5:
            duration, events = case(rows, errors, pid, 1, n, seen, {"max_rows": 3072}, residents)
            counts.update(events)
        if 1 <= n <= 6:
            expect(rows, f"cr6 pulse window=1 seq={n}")
            lines, online = until(rows, "online ", 160)
            first, last = residents.batch(lines, online, n)
        if n == 7:
            residents.finish(rows, 6)
        m = re.fullmatch(fr"cr6 sample={n} us=([1-9]\d*) live={0 if n == 7 else 2}(.*)", next(rows, ""))
        require(m, "checkpoint identity")
        us = int(m[1])
        require(us < 90_000_000, "probe clock outside run")
        if clocks:
            require(0 < us-clocks[-1] <= 30_000_000, "checkpoint clock")
        if 1 <= n <= 6:
            earliest = clocks[-1]+(duration+50000 if n <= 5 else 0)
            require(earliest-clocks[0]-999 <= first*1000 <= last*1000 <= us and us >= earliest, "pulse clock")
        clocks.append(us)
        usage = storage_record(m[2], n, True)
        if n == 4:
            stage = usage
    expect(rows, f"cr6 finished pid={pid} pulses=6")
    require(next(rows, None) is None and next(errors, None) is None, "trailing output")
    return stage, clocks, ledger(counts)


def labels(lines):
    # Bind both sides of each diagnostic handshake before feeding the
    # unmodified business events to the original CR6 case verifiers.
    previous = ""
    count = 0
    for line in lines:
        if not line.startswith("cr63 point="):
            previous = line
            yield line
            continue
        name = line.split("=", 1)[1]
        require(count < len(POINTS) and name == POINTS[count], "RSS marker order")
        count += 1
        following = next(lines, "")
        if name.startswith("wave"):
            require(previous == "cr4 resume-slow wave="+name[-1] and
                    following == f"cr4 forwarded epoch={name[-1]} frame=2 bytes=4194308", "pre-forward point")
        elif name.startswith("drained"):
            require(re.fullmatch(r"slow transport=\d+ paused=0 pending=0 peak=\d+", previous)
                    and following.startswith(f"cr4 sent player=slow epoch={name[-1]} frame=3 "), "drained point")
        else:
            require(previous == "drain observers=3 initial=0 forced=0 backlog=0 workerExits=2" and
                    following.startswith("cr4 finished pid="), "pre-unmap point")
        previous = following
        yield following
    require(count == len(POINTS), "missing diagnostic marker")


def runtime(folder, profile):
    if not profile["tsan"]:
        require(not profile["runtime"] and not (folder/"runtime.log").stat().st_size, "unexpected TSan")
        return None
    lib = profile["runtime"]
    require(lib["package"].startswith("14.2.0-") and re.fullmatch("[0-9a-f]{64}", lib["sha256"]),
            "unverified runtime")
    samples = []
    last = 0
    with (folder/"runtime.log").open("rb") as stream:
        for line in bounded_lines(stream):
            match = re.fullmatch(fr"=={profile['pid']}== (\d+)s \[\d+\]: RSS (\d+) MB: shadow:(\d+) meta:(\d+) .*",
                                 line.decode("ascii"))
            require(match and len(samples) < 2048, "runtime profile identity")
            stamp, rss, shadow, meta = map(int, match.groups())
            require(last <= stamp < 90 and (samples or stamp == 0) and rss > 0 and shadow+meta <= rss,
                    "runtime clock or counters")
            samples.append((rss, shadow, meta))
            last = stamp
    require(last >= 3 and max(s[1] for s in samples) > 0, "short runtime profile")
    peak = max(samples)
    return dict(count=len(samples), last_second=last, rss_mib=peak[0], shadow_mib=peak[1], meta_mib=peak[2])


def replay(folder, digest):
    require(file_digest(folder/"probe.json") == digest, "changed diagnostic manifest")
    p = json.loads((folder/"probe.json").read_bytes())
    pid, tsan = p["pid"], p["tsan"]
    require(p["diagnostic_only"] is True and p["exit"] == 0 and type(tsan) is bool and pid > 0 and
            p["machine"] == "x86_64" and re.fullmatch("[0-9a-f]{64}", p["binary"]), "invalid diagnostic")
    for name in ("trace.log", "native.err", "rss.jsonl", "runtime.log", "sources.json"):
        require(file_digest(folder/name) == p["files"][name], "changed "+name)
    with (folder/"trace.log").open("rb") as log, (folder/"native.err").open("rb") as errors:
        rows = labels(s.decode() for s in bounded_lines(log))
        stage, clocks, totals = trace(rows, bounded_lines(errors), pid, tsan)
    series = []
    with (folder/"rss.jsonl").open("rb") as f:
        for row in bounded_lines(f):
            require(len(series) < 4096, "too many observations")
            series.append(json.loads(row))
    anchors = check_series(series, pid, tsan, stage["mapped"])
    require(abs(anchors["t0"]["us"]-clocks[0]) <= 250000, "unanchored probe clock")
    for n, clock in enumerate(clocks):
        require(abs((clock-clocks[0]) - (anchors[f"t{n}"]["us"]-anchors["t0"]["us"])) <= 250000,
                "displaced checkpoint")
    peak = max((x for x in series if anchors["t3"]["seq"] < x["seq"] <= anchors["held"]["seq"]),
               key=lambda x: x["rss"])
    profile = runtime(folder, p)
    if tsan:
        # The profiler reports whole seconds, independently of the us clock.
        require(abs(profile["last_second"] - anchors["t7"]["end"]//1_000_000) <= 1,
                "runtime profile outside capture")
    return dict(pid=pid, tsan=tsan, stage=stage, totals=totals, anchors=anchors, peak=peak,
                polls=len(series)-len(TAGS), runtime=profile, diagnostic_only=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--evidence-dir", type=Path, required=True)
    parser.add_argument("--sha256", required=True)
    args = parser.parse_args()
    result = replay(args.evidence_dir, args.sha256)
    print(json.dumps(result, indent=2))
