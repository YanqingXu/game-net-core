# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""CR6.1 diagnostic capture only. Never produce a CR6 qualification record."""

import argparse
from collections import Counter
from contextlib import ExitStack
import json
from pathlib import Path
import platform
import re
import subprocess
import threading

from run_gateway_client_endurance import candidate, configuration
from verify_gateway_client_endurance import bounded_lines, storage_record
from verify_gateway_client_windows import Residents, case, expect, ledger, until
from verify_gateway_online import file_digest, take
from verify_gateway_pages import PageHistory, transition
from verify_gateway_traces import require

WINDOW_TIMEOUT_S = 45


def allocation(line, ticket, pid, *, resident_only=False):
    m = re.fullmatch(fr"probe ticket={ticket} pid={pid} alloc=(\d+)/(\d+) freed=(\d+)/(\d+) peak=(\d+)", line)
    require(m, "probe ticket")
    calls, size, releases, freed, peak = map(int, m.groups())
    require((calls, size) == (releases, freed), "unreturned large requests")
    if ticket % 20 == 4 and not resident_only:
        require(calls > 0 and calls*262144 <= size <= calls*peak and 4 << 20 <= peak <= size,
                "missing bulk allocation")
    else:
        require(not (calls or size or peak), "unexpected large request")
    return dict(calls=calls, requested=size, peak=peak)


def linux_maps(lines):
    result = Counter()
    start = end = 0
    fields = {}
    group = None

    def close():
        if group is None:
            return
        require(set(fields) == {"Rss", "Private_Dirty", "Anonymous"}, "missing smaps field")
        rss = fields["Rss"]
        require(max(fields.values()) <= rss <= end-start, "impossible smaps counters")
        result.update(rss=rss, dirty=fields["Private_Dirty"], anonymous=fields["Anonymous"])
        result[group] += rss
        result[group+"_size"] += end-start
        result[group+"_count"] += 1

    for line in lines:
        if match := re.match(r"^([0-9a-f]+)-([0-9a-f]+) ", line):
            close()
            previous = end
            start, end = (int(v, 16) for v in match.groups())
            require(previous <= start < end, "overlapping maps")
            parts = line.split(None, 5)
            group = "unnamed" if len(parts) == 5 else "heap" if parts[5].strip() == "[heap]" else "other"
            fields = {}
        elif match := re.fullmatch(r"(Rss|Private_Dirty|Anonymous):\s+(\d+) kB\s*", line):
            require(group and match[1] not in fields, "misplaced smaps field")
            fields[match[1]] = int(match[2])*1024
    close()
    require(result["rss"] and result["heap_count"] and result["unnamed_count"], "empty smaps")
    return dict(result)


def capture(build, path, windows, *, study=None):
    if study is None:
        require(8 <= windows <= 24, "diagnostic window count")
        args = ["--cr61-probe", str(windows)]
    else:
        from verify_gateway_origins import spec
        require(platform.system() == "Windows" and windows == spec(study), "wrong study")
        args = ["--cr62-probe", str(windows), study]
    path.mkdir(parents=True, exist_ok=False)
    system = platform.system()
    binary = (build/("gateway_consumer.exe" if system == "Windows" else "gateway_consumer")).resolve(strict=True)
    cache = configuration(build, diagnostic=True)
    require(cache["CMAKE_BUILD_TYPE"] == "Release", "probe requires Release")
    source = Path(cache["CMAKE_HOME_DIRECTORY"])
    snapshot = candidate(source)
    profile = dict(diagnostic_only=True, windows=windows, system=system, binary=file_digest(binary),
                   storage=cache["GATEWAY_RECOVERY_STORAGE"] == "ON")
    if study:
        require(profile["storage"], "need CR6.1 stage storage")
        profile["study"] = study
    with ExitStack() as stack, (path/"trace.log").open("xb") as log, (path/"native.err").open("xb") as errors, \
            (path/"maps.jsonl").open("x", encoding="ascii") as maps, subprocess.Popen(
            [str(binary), *args], cwd=binary.parent, stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=errors) as child:
        timer = threading.Timer(65*windows+50 if study else WINDOW_TIMEOUT_S*windows, child.kill)
        timer.start()
        try:
            if study:
                from gateway_windows_threads import Census
                census = Census(child, stack.enter_context((path/"threads.jsonl").open("x", encoding="ascii")))
                stack.callback(census.close)
            profile["pid"] = child.pid
            ticket = 0
            while line := child.stdout.readline(513):
                require(len(line) <= 512 and line.endswith(b"\n"), "probe line")
                log.write(line)
                if line.startswith(b"cr6 sample="):
                    require(line.startswith(f"cr6 sample={ticket} ".encode()), "probe sequence")
                    if study:
                        census.record(ticket)
                    if system == "Linux":
                        root = Path("/proc", str(child.pid))
                        with (root/"smaps").open(encoding="ascii", errors="replace") as stream:
                            values = linux_maps(stream)
                        values.update(pid=child.pid, ticket=ticket, threads=len(list((root/"task").iterdir())))
                        print(json.dumps(values), file=maps, flush=True)
                    ticket += 1
                    log.flush()
                    child.stdin.write(b"\n")
                    child.stdin.flush()
            require(child.wait(timeout=5) == 0 and ticket == windows*20+2, "diagnostic exit")
            if study:
                census.finish()
        finally:
            timer.cancel()
            if child.poll() is None:
                child.kill()
    require(file_digest(binary) == profile["binary"] and candidate(source) == snapshot, "changed diagnostic")
    (path/"sources.json").write_bytes(json.dumps(snapshot, sort_keys=True, indent=2).encode())
    profile["source_sha256"] = file_digest(path/"sources.json")
    profile["files"] = {name: file_digest(path/name) for name in ("trace.log", "native.err", "maps.jsonl")}
    if study:
        profile["files"]["threads.jsonl"] = file_digest(path/"threads.jsonl")
    (path/"probe.json").write_text(json.dumps(profile, indent=2), encoding="utf-8")


def arena(rows, maps, ticket, pid, terminal):
    m = re.fullmatch(fr"arena ticket={ticket} size=(\d+) used=(\d+) free=(\d+) mapped=(\d+) regions=(\d+)",
                     take(rows))
    require(m, "missing arena")
    size, used, free, mapped, regions = map(int, m.groups())
    require(used+free == size and used and bool(mapped) == bool(regions), "inconsistent allocator")
    view = json.loads(next(maps, b"{}"))
    require(view.get("ticket") == ticket and view["pid"] == pid and
            all(type(v) is int and v >= 0 for v in view.values()) and
            (1 if terminal else 6) <= view["threads"] <= 32, "smaps identity")
    groups = ("heap", "unnamed", "other")
    require(sum(view[g] for g in groups) == view["rss"] >= max(view["anonymous"], view["dirty"]) and
            all(view[g+"_count"] and view[g] <= view[g+"_size"] for g in groups), "smaps counters")
    return dict(view, arena=size, used=used, free=free, mapped=mapped, regions=regions)


def replay(profile, rows, errors, maps):
    pid, windows = profile["pid"], profile["windows"]
    study = profile.get("study")
    idle = study == "residents"
    win = profile["system"] == "Windows"
    last = 20*windows+1
    entries, snapshots, changes = [], [], []
    history = PageHistory(pid, 6, last)

    def checkpoint(ticket, wait_us=0):
        final = ticket == last
        stage = (ticket-1) % 20 + 1 if ticket and not final and not idle else 0
        bulk = allocation(take(rows), ticket, pid, resident_only=idle)
        if win:
            s = history.read(take(rows), rows)
            info = dict(private=s.private, working_set=s.working_set, threads=sorted(s.threads),
                        home=len(s.root)*4096, residual=s.residual, guarded=s.guarded_bytes)
        else:
            info = arena(rows, maps, ticket, pid, final)
        heap = r" heap=([1-9]\d*)/([1-9]\d*)" if win else ""
        match = re.fullmatch(fr"cr6 sample={ticket} us=([1-9]\d*) live={0 if final else 2}" + heap + "(.*)",
                             take(rows))
        require(match, "unpaired diagnostic checkpoint")
        us = int(match[1])
        limit = 65*windows + 50 if study else windows*WINDOW_TIMEOUT_S
        require(us < limit * 1_000_000 and (not ticket or us > entries[-1]["us"]),
                "invalid diagnostic clock")
        require(not ticket or us >= entries[-1]["us"]+wait_us, "shortened stage")
        usage = storage_record(match.groups()[-1], stage, profile["storage"])
        if usage:
            require(all(usage[key] >= value for key, value in bulk.items()), "missing large allocation")
        if win:
            s.heap = (int(match[2]), int(match[3]))
            # HeapSummary accounting and process PrivateUsage are distinct
            # measurements. Never subtract one from the other.
            require(s.heap[0] <= s.heap[1] <= 128 << 20, "bad default heap")
            info.update(allocated=s.heap[0], committed=s.heap[1])
            snapshots.append(s)
        entries.append(dict(info, ticket=ticket, us=us, stage=stage, bulk=bulk, storage=usage))
        for distance in (1, 20):
            if ticket < distance or (distance == 20 and (final or ticket == 20)):
                continue
            before = ticket-distance
            if win:
                delta = transition(snapshots[before], s)
                if study:
                    old = snapshots[before]
                    delta["other_delta"] = 4096 * (sum(r[2] for r in s.other) - sum(r[2] for r in old.other))
                    delta["committed_delta"] = s.heap[1] - old.heap[1]
                    delta["allocated_delta"] = s.heap[0] - old.heap[0]
                root_only = (delta["other_unchanged"] and not delta["appeared"] and not delta["disappeared"]
                             and not delta["residual_delta"] and delta["private_delta"] != 0)
                if root_only:
                    require((delta["added"]-delta["removed"])*4096 == delta["private_delta"], "page mismatch")
                delta.update(root_only=root_only)
            else:
                delta = {key: info[key]-entries[before][key] for key in
                         ("arena", "used", "free", "mapped", "rss", "heap", "unnamed", "anonymous", "dirty")}
            changes.append(dict(delta, start=before, end=ticket))

    if study:
        expect(rows, f"cr62 study={study} pid={pid}")
    expect(rows, f"cr6 start pid={pid} windows={windows}")
    residents = Residents(rows)
    if study:
        owners = re.fullmatch(r"cr62 owners=([1-9]\d*(?:/[1-9]\d*){5})", take(rows))
        require(owners, "missing owner registration")
        ids = list(map(int, owners[1].split("/")))
        require(len(set(ids)) == 6, "owner alias")
    checkpoint(0)
    seen = set()
    for window in range(1, windows+1):
        counts = Counter()
        for tick in range(1, 21):
            seq = (window-1)*20 + tick
            wait_us = 0
            if tick <= 5 and not idle:
                duration, events = case(rows, errors, pid, window, tick, seen, {"max_rows": 3072}, residents)
                counts.update(events)
                delay = 15000000 if study == "shift" and tick == 1 else 0
                wait_us = duration+50000+delay
            expect(rows, f"cr6 pulse window={window} seq={seq}")
            lines, online = until(rows, "online ", 160)
            first, end = residents.batch(lines, online, seq)
            checkpoint(seq, wait_us)
            require(entries[-2]["us"] + wait_us - entries[0]["us"] - 999 <=
                    first*1000 <= end*1000 <= entries[-1]["us"], "resident outside diagnostic interval")
            if tick > 5:
                fifth = entries[seq-tick+5]["us"]
                require(entries[-1]["us"] - fifth >= (tick-5)*100000, "shortened diagnostic cadence")
        if not idle:
            ledger(counts)
        if study:
            from verify_gateway_origins import pacing
            pacing(study, [e["us"] for e in entries[-21:]])
    residents.finish(rows, last-1)
    checkpoint(last)
    expect(rows, f"cr6 finished pid={pid} pulses={last-1}")
    require(all(next(stream, None) is None for stream in (rows, errors, maps)), "trailing probe data")
    return dict(profile=profile, entries=entries, changes=changes, **({"owners": ids} if study else {}))


def verify(path):
    profile = json.loads((path/"probe.json").read_bytes())
    require("study" not in profile and profile["diagnostic_only"] is True and 8 <= profile["windows"] <= 24 and
            type(profile["storage"]) is bool and profile["system"] in ("Windows", "Linux") and
            profile["pid"] > 0 and re.fullmatch("[0-9a-f]{64}", profile["binary"]), "diagnostic profile")
    if "source_sha256" in profile:
        require(profile["source_sha256"] == file_digest(path/"sources.json"), "changed probe source record")
    for name in ("trace.log", "native.err", "maps.jsonl"):
        require(profile["files"][name] == file_digest(path/name), "changed probe evidence")
    with (path/"trace.log").open("rb") as log, (path/"native.err").open("rb") as errors, \
            (path/"maps.jsonl").open("rb") as maps:
        return replay(profile, (line.decode() for line in bounded_lines(log)), bounded_lines(errors),
                      bounded_lines(maps, 1024))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--evidence-dir", type=Path, required=True)
    parser.add_argument("--build-dir", type=Path, help="capture a new diagnostic before replay")
    parser.add_argument("--windows", type=int, default=10)
    args = parser.parse_args()
    if args.build_dir:
        capture(args.build_dir, args.evidence_dir, args.windows)
    result = verify(args.evidence_dir)
    (args.evidence_dir/"result.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    print("CR6.1 diagnostic only", result["profile"]["system"], result["profile"]["pid"], len(result["entries"]))
