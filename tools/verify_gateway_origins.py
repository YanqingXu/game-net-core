# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Windows CR6.2 origin study. Diagnostics never qualify a release."""

import argparse
from collections import Counter
import json
from pathlib import Path
import re

from verify_gateway_client_endurance import bounded_lines, evaluate
from verify_gateway_online import file_digest
from verify_gateway_traces import require


def spec(study):
    require(study in ("mixed", "residents", "shift"), "unknown diagnostic study")
    return 62 if study == "mixed" else 13


def control_actions(mode):
    if mode in ("idle", "inert"):
        return {}
    action = mode.removeprefix("late-")
    require(action in ("startup", "socket", "pair"), "unknown control")
    if action == mode:
        return {0: action}
    return {30: action} if action == "startup" else {0: "startup", 30: action}


def idle_observation(index, line):
    deadlines = (315, 420, 615, 735)
    stamp = re.fullmatch(fr"{index} ([0-9]+)", line)
    require(0 <= index < len(deadlines) and stamp and
            0 <= int(stamp[1])-deadlines[index]*1000000 <= 500000, "idle observation")
    return dict(ticket=index, us=int(stamp[1]), threads=None)


def classify(entry, refs):
    worker, ordinary = refs["worker"], refs["ordinary"]
    require(all(type(v) is int and v > 0 for v in (worker, ordinary, entry)) and
            worker != ordinary, "missing or ambiguous reference entry")
    return "pool" if entry == worker else "ordinary" if entry == ordinary else "unknown"


def lifetime(pid, tid, born):
    require(all(type(v) is int and v > 0 for v in (pid, tid, born)), "invalid lifetime")
    return pid, tid, born


def components(private, added, removed, other, residual):
    require(min(added, removed) >= 0 and other % 4096 == 0, "invalid pages")
    home = (added - removed)*4096
    require(private == home + other + residual, "unexplained private bytes")
    return home


def pacing(study, clocks):
    require(len(clocks) == 21 and 60000000 <= clocks[-1]-clocks[0] <= 65000000 and
            all(0 < b-a <= 30000000 for a, b in zip(clocks, clocks[1:])), "diagnostic window")
    first = 0 if study == "residents" else 5
    if study == "shift":
        require(clocks[1]-clocks[0] >= 15000000, "missing phase delay")
    step = (clocks[-1]-clocks[first])/(20-first)
    require(step > 500000 and all(abs(clocks[i]-clocks[first]-(i-first)*step) <= 500000
                                  for i in range(first+1, 21)), "diagnostic cadence")


def reconcile(records, pid, quiet, owners=None, *, control=False):
    """Track complete generations. Never infer a creator from a module name."""
    require(len(quiet) >= 3 and len(records) == len(quiet)+2, "unpaired thread records")
    header, tail = records[0], records[-1]
    require(header.get("pid") == pid == tail["pid"] and header.get("control"), "wrong target")
    created = header["created"]
    require(created > 0 and abs((records[1]["start"]-created)/10 - quiet[0]["us"]) <= 250000,
            "unanchored process start")
    ctrl = header["control"]
    refs = ctrl["refs"]
    require(ctrl["pid"] > 0 and ctrl["pid"] != pid and set(refs) == set(ctrl["tids"]) == {"worker", "ordinary"}
            and len(set(ctrl["tids"].values())) == 2 and min(ctrl["tids"].values()) > 0, "control identity")
    classify(refs["worker"], refs)
    require(set(refs.values()) == {1, 2}, "non-contiguous calibration")
    images = {int(k): v for k, v in ctrl["images"].items()}
    require(set(images) == set(refs.values()) and all(images.values()), "missing calibration images")
    active, seen, present = set(), {}, []
    mismatches = []
    previous = created
    for n, (row, sample) in enumerate(zip(records[1:-1], quiet)):
        require(row["pid"] == pid and row["ticket"] == n == sample["ticket"] and
                previous <= row["start"] <= row["end"] and 1 <= len(row["live"]) <= 32, "census order")
        # System creation times are wall-clock readings, not the two
        # monotonic qualification clocks. Reject grossly displaced records.
        if n:
            delta = (row["start"]-records[1]["start"])/10
            require(abs(delta - (sample["us"] - quiet[0]["us"])) <= 1000000, "displaced census")
        current = set()
        tids = set()
        for tid, born, entry, module in row["live"]:
            key = lifetime(pid, tid, born)
            require(tid not in tids and created <= born <= row["end"], "thread identity")
            tids.add(tid)
            kind = classify(entry, refs)
            require(entry in images or entry == len(images)+1, "skipped entry ordinal")
            require(isinstance(module, str) and module and images.setdefault(entry, module) == module,
                    "entry image changed")
            if key in seen:
                require(key in active and entry == seen[key]["entry"], "resurrected or changed entry")
            else:
                require(not n or born >= records[n]["start"], "late introduction of old thread")
                seen[key] = dict(tid=tid, born=born, entry=entry, module=module, kind=kind, first=n,
                                 created_ms=(born-created)/10000)
            seen[key]["last"] = n
            current.add(key)
        retired = set()
        for tid, born, end in row["exited"]:
            key = lifetime(pid, tid, born)
            require(key in active-current and key not in retired and
                    max(born, records[n]["start"]) <= end <= row["end"], "retirement chronology")
            seen[key].update(exit=end, exit_ms=(end-created)/10000, lifetime_ms=(end-born)/10000)
            retired.add(key)
        require(retired == active-current, "unpaired retirement")
        active, previous = current, row["end"]
        present.append(current)
        expected = sample["threads"]
        count = len(expected) if isinstance(expected, list) else expected
        if count is not None and count != len(current):
            mismatches.append(dict(ticket=n, sampled=count, observed=len(current)))
    require(tail["end"] >= previous, "process exit chronology")
    for tid, born, end in tail["terminal"]:
        key = lifetime(pid, tid, born)
        require(key in active and max(born, records[-2]["start"]) <= end <= tail["end"], "terminal exit")
        active = active - {key}
        seen[key].update(exit=end, exit_ms=(end-created)/10000, lifetime_ms=(end-born)/10000)
    require(not active, "missing terminal exit")
    last_exit = {}
    for key, item in sorted(seen.items(), key=lambda pair: pair[0][2]):
        require(last_exit.get(key[1], 0) <= key[2], "overlapping thread generations")
        last_exit[key[1]] = item["exit"]
    # The diagnostic reports the actual six live owner TIDs before sample 0.
    # For the uninstrumented executable require five ordinary entries plus
    # its main executable entry to persist through every live checkpoint.
    persistent = set.intersection(*present[:-1])
    executable = ("gateway_idle_control.exe" if control == "inert" else
                  "gateway_origin_control.exe" if control else "gateway_consumer.exe")
    main = [k for k in persistent if seen[k]["module"] == executable]
    require(len(main) == 1 and main[0] in present[-1] and seen[main[0]]["kind"] == "unknown", "coordinator")
    require(main[0][2]-created <= 2500000, "main thread creation")
    # The coordinator is blocked on the final ACK (or still sleeping).
    coordinator_end = seen[main[0]]["exit"]
    require(previous <= coordinator_end <= tail["end"], "early coordinator exit")
    if control:
        minimum = 750 if control == "inert" else 810
        require(coordinator_end - created >= minimum*10000000 and
                tail["end"] - coordinator_end <= 2500000, "control coordinator lifetime")
    ordinary = {k for k in persistent if seen[k]["kind"] == "ordinary"}
    require(len(ordinary) == (0 if control else 5) and not ordinary.intersection(present[-1]),
            "resident loop lifetime")
    witnessed = ordinary | set(main)
    if owners is not None:
        require(len(owners) == 6 and owners[0] == main[0][1] and {k[1] for k in witnessed} == set(owners),
                "wrong resident TID")
    for k, item in seen.items():
        item["role"] = ("coordinator" if k in main else "loop" if k in ordinary else
                        "already-present" if control == "inert" and item["first"] == 0 else
                        "startup" if item["first"] == 0 else "additional")
    return dict(pid=pid, tickets=len(quiet), references=ctrl, threads=list(seen.values()),
                count_differences=mismatches, owner_registration=owners,
                changes=[i for i in range(1, len(present)) if present[i-1] != present[i]])


def read_records(path):
    with path.open("rb") as stream:
        records = []
        for row in bounded_lines(stream, 8192):
            require(len(records) < 1244, "too many thread samples")
            records.append(json.loads(row))
    return records


def control_report(folder, digest):
    path = folder/"control.json"
    require(file_digest(path) == digest, "changed process control")
    profile = json.loads(path.read_bytes())
    mode, pid = profile["mode"], profile["pid"]
    require(profile["diagnostic_only"] is True and re.fullmatch("[0-9a-f]{64}", profile["binary"]),
            "invalid process control")
    actions = control_actions(mode)
    for name in ("trace.log", "native.err", "threads.jsonl"):
        require(profile["files"][name] == file_digest(folder/name), "changed control log")
    require(not (folder/"native.err").stat().st_size, "control error")
    rows = []
    sockets = 0
    with (folder/"trace.log").open("rb") as stream:
        for n, raw in enumerate(bounded_lines(stream, 256)):
            if mode == "inert":
                rows.append(idle_observation(n, raw.decode("ascii")))
                continue
            action = actions.get(n, "wait")
            sockets = {"socket": 1, "pair": 2}.get(action, sockets)
            match = re.fullmatch(fr"control {mode} pid={pid} tick={n} us=(\d+) action={action} sockets={sockets}",
                                 raw.decode("ascii"))
            require(n < 271 and match and n*3000000 <= int(match[1]) <= n*3000000+500000,
                    "control phase or clock")
            rows.append(dict(ticket=n, us=int(match[1]), threads=None))
    require(len(rows) == (4 if mode == "inert" else 271), "incomplete control")
    records = read_records(folder/"threads.jsonl")
    census = reconcile(records, pid, rows, control=mode)
    duration = (records[-1]["end"] - records[0]["created"])/10000000
    expected = 750 if mode == "inert" else 810
    require(expected <= duration <= expected + 5, "control duration")
    census["elapsed_seconds"] = duration
    return dict(profile=profile, census=census, actions=[dict(tick=n, action=a, us=rows[n]["us"])
                                                        for n, a in actions.items()])


def source_profile(folder, digest):
    require(file_digest(folder/"probe.json") == digest, "changed original probe")
    profile = json.loads((folder/"probe.json").read_bytes())
    study = profile["study"]
    require(profile["windows"] == spec(study) and profile["diagnostic_only"] is True and
            profile["storage"] is True and profile["system"] == "Windows" and
            re.fullmatch("[0-9a-f]{64}", profile["binary"]) and profile["pid"] > 0, "study identity")
    require(profile["source_sha256"] == file_digest(folder/"sources.json"), "wrong study sources")
    for name in ("trace.log", "native.err", "threads.jsonl", "maps.jsonl"):
        require(profile["files"][name] == file_digest(folder/name), "changed study data")
    return profile


def study_report(folder, digest):
    from verify_gateway_recovery_resources import replay
    profile = source_profile(folder, digest)
    with (folder/"trace.log").open("rb") as log, (folder/"native.err").open("rb") as errors, \
            (folder/"maps.jsonl").open("rb") as maps:
        report = replay(profile, (r.decode() for r in bounded_lines(log)), bounded_lines(errors), bounded_lines(maps))
    tickets = report["entries"]
    records = read_records(folder/"threads.jsonl")
    census = reconcile(records, profile["pid"], tickets, report["owners"])
    for delta in report["changes"]:
        delta["home_delta"] = components(delta["private_delta"], delta["added"], delta["removed"],
                                         delta["other_delta"], delta["residual_delta"])
    report["census"] = census
    report["duration_us"] = tickets[-2]["us"]-tickets[0]["us"]
    report["measured_us"] = tickets[-2]["us"]-tickets[40]["us"]
    report["stages"] = sum(bool(row["storage"]) for row in tickets)
    require(report["stages"] == (0 if profile["study"] == "residents" else 5*profile["windows"]),
            "study stage count")
    return report


def tick_changes(quiet):
    deltas = []
    for before, after in zip(quiet, quiet[1:]):
        diff = {k: after[k]-before[k] for k in ("private", "committed", "allocated", "threads")}
        if any(diff.values()):
            deltas.append(dict(start=before["ticket"], end=after["ticket"], **diff))
    return deltas


def process_report(folder, digest, run_digest, *, smoke=False):
    # Resource acceptance is independent. A census can never promote a failed capture.
    require(run_digest and file_digest(folder/"threads.jsonl") == digest, "missing run pin or changed census")
    result = evaluate(folder, smoke=smoke, run_sha256=run_digest)
    require(result["system"] == "Windows" and "storage" in result, "wrong measured profile")
    quiet = []
    with (folder/"measured/samples.jsonl").open("rb") as stream:
        for row in map(json.loads, bounded_lines(stream)):
            if row["ticket"] >= 0:
                quiet.append(dict(ticket=row["ticket"], us=row["us"], private=row["values"]["private"],
                                  threads=row["values"]["threads"]))
    with (folder/"measured/pressure.log").open("rb") as log:
        heap = [re.search(rb" heap=(\d+)/(\d+)", row) for row in bounded_lines(log) if row.startswith(b"cr6 sample=")]
    require(len(quiet) == len(heap) and all(heap), "missing heap data")
    for item, match in zip(quiet, heap):
        item.update(allocated=int(match[1]), committed=int(match[2]))
    census = reconcile(read_records(folder/"threads.jsonl"), result["pid"], quiet)
    return dict(census=census, tickets=quiet, changes=tick_changes(quiet[0 if smoke else 40:-1]),
                thread_sha256=digest, run_sha256=run_digest, resource_passed=result["passed"], smoke=smoke)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--evidence-dir", type=Path, required=True)
    parser.add_argument("--sha256", help="pinned digest of probe.json, control.json or the external threads.jsonl")
    parser.add_argument("--control", action="store_true", help="replay a standalone process contrast")
    parser.add_argument("--run-sha256", help="select formal replay and check the separately retained run digest")
    parser.add_argument("--study", choices=("residents", "shift", "mixed"))
    parser.add_argument("--build-dir", type=Path, help="capture a new diagnostic")
    args = parser.parse_args()
    folder = args.evidence_dir
    if args.build_dir:
        from verify_gateway_recovery_resources import capture
        require(args.study and not args.control and not args.run_sha256 and not args.sha256, "select a fresh study")
        capture(args.build_dir, folder, spec(args.study), study=args.study)
        print("Retain probe.json SHA-256 before replay:", file_digest(folder/"probe.json"))
    else:
        require(args.sha256 and not args.study, "pin original digest for replay")
        require(not (args.control and args.run_sha256), "ambiguous evidence type")
        if args.control:
            result = control_report(folder, args.sha256)
        elif args.run_sha256:
            result = process_report(folder, args.sha256, args.run_sha256)
        else:
            result = study_report(folder, args.sha256)
        (folder/"origins.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
        print("Thread observations", result["census"]["pid"], result["census"]["tickets"],
              Counter(t["kind"] for t in result["census"]["threads"]))
