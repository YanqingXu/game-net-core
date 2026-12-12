# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Compare each replacement round with the following 99 rounds on the same routes."""

from bisect import bisect_right
from collections import Counter, defaultdict
import csv
import gzip
import re
from statistics import median
import struct

MODES = ("control", "split", "send", "stacks")
WAVES = (100, 200, 300, 400)
LANES = 256
ROUNDS = 500
PAIRS = 12
HEADER = re.compile(r"^\s*(\d+)\s*/\s*(\d+)\s+(\d+)\.(\d{1,9}):\s+cpu-clock:")
FRAME = re.compile(r"^\s*[\da-f]+\s+(.+?)\s+\(([^)]*)\)\s*$")
PATTERNS = {
    "tcp_send": r"tcp_sendmsg|tcp_push|tcp_write_xmit|tcp_transmit_skb",
    "tcp_input": r"tcp_data_queue|tcp_v4_rcv|tcp_rcv_established|tcp_ack\b|tcp_v4_do_rcv",
    "tcp_read": r"tcp_recvmsg|tcp_cleanup_rbuf|tcp_send_ack",
    "tcp_alloc": r"kmem_cache|__alloc_skb|__kmalloc|alloc_pages|free_skb|skb_release",
    "softirq": r"softirq|net_rx_action|process_backlog",
    "ring_enter": r"io_uring_enter|::flushOnce",
    "ring_send": r"\bio_send(?:msg)?\b",
    "ring_recv": r"\bio_recv(?:msg)?\b",
    "hub": r"IoUringTcpConnectionHub",
    "event_loop": r"EventLoop::loop|IoUringEventLoopPump",
    "observer": r"sampleProcessHighWater|openDescriptorCount|residentBytes",
    "userspace_send": r"\bsend(?:to)?\b|sendExact",
}
CATEGORIES = {name: re.compile(pattern) for name, pattern in PATTERNS.items()}


def require(ok, why):
    if not ok:
        raise ValueError(why)


def plan(repeat):
    # Rotate slots across each block of four runs. Pair zero is warm-up only.
    for index in range(PAIRS + 1):
        offset = (index + repeat - 1) % len(MODES)
        for mode in MODES[offset:] + MODES[:offset]:
            yield index, mode


def contrast(series):
    require(len(series) == ROUNDS, "incomplete churn")
    return median(series[i] - median(series[i + 1:i + 100]) for i in WAVES)


def read_calls(data, durations):
    require(len(data) == 16 * LANES * ROUNDS and len(durations) == ROUNDS,
            "incomplete send trace")
    values = []
    calls = 0
    for index, (ns, count) in enumerate(struct.iter_unpack("<QQ", data)):
        require(ns > 0 and count > 0, "unmeasured call")
        if index % LANES == 0:
            values.append([])
        values[-1].append(ns)
        calls += count
    require(all(sum(row) <= duration for row, duration in zip(values, durations)),
            "sendExact outside the peer send phase")
    return values, calls


def route_deltas(rows):
    require(len(rows) == ROUNDS and all(len(row) == LANES for row in rows), "bad route matrix")
    results = defaultdict(list)
    for wave, start in enumerate(WAVES):
        # Compare per-round sums at identical positions, retaining negative contrasts.
        for name, indices in (("new", range(wave * 64, (wave + 1) * 64)),
                              ("kept", [i for i in range(LANES) if i // 64 != wave]),
                              ("all_calls", range(LANES))):
            totals = [sum(row[i] for i in indices) for row in rows[start:start + 100]]
            delta = totals[0] - median(totals[1:])
            results[name + "_us"].append(delta / 1000)
            results[name + "_ns_per_route"].append(delta / len(indices))
    return {key: median(values) for key, values in results.items()}


def samples(stream):
    entry = None
    for line in stream:
        header = HEADER.match(line)
        if header:
            if entry is not None:
                yield entry
            pid, tid, seconds, fraction = header.groups()
            frames = []
            entry = (int(seconds) * 10**9 + int(fraction.ljust(9, "0")), pid, tid, frames)
        elif entry is not None and (match := FRAME.match(line)):
            symbol, dso = match.groups()
            frames.append((symbol.split("+0x")[0], dso))
    if entry is not None:
        yield entry


def stack_groups(stream, windows, categories=CATEGORIES):
    # perf and steady_clock both use CLOCK_MONOTONIC. Exclude all snapshots,
    # connection setup, initial 100 rounds, poll/read time and cleanup.
    begins = [w[0] for w in windows]
    groups = defaultdict(Counter)
    for tick, pid, tid, frames in samples(stream):
        index = bisect_right(begins, tick) - 1
        if index < 0 or tick >= windows[index][1] or not frames:
            continue
        arm = "first" if windows[index][2] else "later"
        who = "owner" if pid == tid else "peer"
        out = groups[arm + "-" + who]
        out["samples"] += 1
        leaf, dso = frames[0]
        if "kernel" in dso or "vmlinux" in dso:
            out["kernel"] += 1
        elif "unknown" in dso:
            out["unresolved"] += 1
        else:
            out["user"] += 1
        out["leaf " + leaf] += 1
        stack = "\n".join(name for name, _ in frames)
        for category, pattern in categories.items():
            if pattern.search(stack):
                out[category] += 1
    return dict(groups)


def analyze(probe, directory, mode):
    # Reuse the exact listener, byte, shutdown and RTT checks from the prior run.
    metrics = probe.ref.churn_sample(directory)
    base = probe.analyze(directory, "control" if mode == "control" else "split")
    latency = [v for v, in struct.iter_unpack("<Q", (directory / "rtt.bin").read_bytes())]
    p99 = [sorted(latency[i:i + LANES])[253] for i in range(0, len(latency), LANES)]
    doc = probe.ref.cpu.read_json(directory / "metrics.json")["measurements"]
    result = dict(**metrics, first_p99_us=contrast(p99),
                  shutdown_ms=doc["server_shutdown_milliseconds"],
                  first_tail_count=base["after_replacement"], tail_count=base["tail_echoes"])
    require((directory / "sends.bin").exists() == (mode == "send")
            and (directory / "stacks.gz").exists() == (mode == "stacks"), "mixed probes")
    if mode == "control":
        return result, {}
    groups, _ = probe.windows(directory / "schedule.csv", "split")
    for section in ("send", "drain"):
        for field in ("wall", "peer_cpu", "owner_cpu", "peer_wait", "owner_wait"):
            name = section + "_" + field + "_us"
            result[name] = contrast([r[field] for r in groups[section]]) / 1000
    if mode == "send":
        durations = [row["wall"] for row in groups["send"]]
        rows, calls = read_calls((directory / "sends.bin").read_bytes(), durations)
        result.update(route_deltas(rows), send_calls=calls,
                      outside_us=contrast([time - sum(row) for time, row in zip(durations, rows)]) / 1000)
    if mode != "stacks":
        return result, {}
    with (directory / "schedule.csv").open(newline="") as stream:
        stamps = list(csv.DictReader(stream))
    windows = [(int(stamps[i * 3]["end_ns"]), int(stamps[i * 3 + 1]["begin_ns"]), i in WAVES)
               for i in range(100, ROUNDS)]
    with gzip.open(directory / "stacks.gz", "rt", errors="replace") as stream:
        buckets = stack_groups(stream, windows)
    for name in ("later-owner", "later-peer"):
        require(buckets.get(name, {}).get("samples", 0) > 0, "missing perf thread samples")
    return result, buckets


def summarize(probe, root, repeat, smoke=False):
    rows = []
    pooled = defaultdict(Counter)
    for run, mode in plan(repeat):
        if smoke and (run > 1 or mode == "stacks"):
            continue
        trial, groups = analyze(probe, root / f"{run:02}-{mode}", mode)
        if run == 0:
            continue
        rows.append(dict(run=run, mode=mode, **trial))
        for name, counts in groups.items():
            pooled[name].update(counts)
    medians = {}
    for mode in MODES:
        selected = [row for row in rows if row["mode"] == mode]
        if smoke and not selected:
            continue
        require(len(selected) == (1 if smoke else PAIRS), "incomplete trial series")
        medians[mode] = {k: median(r[k] for r in selected) for k in selected[0] if k not in ("mode", "run")}
        medians[mode]["positive_p99_runs"] = sum(r["first_p99_us"] > 0 for r in selected)
    if not smoke:
        for who in ("owner", "peer"):
            require(pooled["first-" + who]["samples"] > 0, "empty first round stack group")
    return dict(medians=medians, samples={k: dict(v) for k, v in pooled.items()}, trials=rows)
