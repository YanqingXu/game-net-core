# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""CR6.2 thread, page and control counterexamples."""

import copy
import json
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2]/"tools"))
from verify_gateway_origins import classify, lifetime, components, spec, pacing, reconcile
from verify_gateway_traces import TraceError


def reject(fn, *args, **kwargs):
    try:
        fn(*args, **kwargs)
    except TraceError:
        return
    raise AssertionError(f"accepted invalid input to {fn.__name__}")


def controls():
    ref = dict(worker=1, ordinary=2)
    if [classify(x, ref) for x in (1, 2, 3)] != ["pool", "ordinary", "unknown"]:
        raise AssertionError("entry calibration")
    reject(classify, 1, dict(worker=1, ordinary=1))
    reject(classify, 0, ref)
    reject(classify, 3, dict(worker=0, ordinary=2))
    if lifetime(8, 2, 100) == lifetime(8, 2, 101):
        raise AssertionError("thread ID reuse")
    for args in ((0, 1, 1), (1, 0, 1), (1, 1, 0)):
        reject(lifetime, *args)
    if components(12288, 7, 3, -8192, 4096) != 16384:
        raise AssertionError("lost pages")
    reject(components, 16384, 7, 3, -8192, 4096)
    reject(components, 0, -1, 0, 4096, 0)
    if spec("mixed") != 62 or spec("residents") != 13 or spec("shift") != 13:
        raise AssertionError("wrong control length")
    reject(spec, "formal")
    idle = [i*3000000 for i in range(21)]
    pacing("residents", idle)
    reject(pacing, "residents", [0, 35]+idle[2:])
    reject(pacing, "residents", idle[:-1])
    reject(pacing, "shift", idle)
    from verify_gateway_origins import control_actions, idle_observation
    if control_actions("idle") or control_actions("inert") or control_actions("late-socket") != {0: "startup", 30: "socket"}:
        raise AssertionError("wrong control contrast")
    reject(control_actions, "formal")
    idle_observation(0, "0 315000005")
    reject(idle_observation, 0, "0 300000000")
    reject(idle_observation, 1, "2 420000000")
    reject(idle_observation, 2, "2 618000000")
    reject(idle_observation, 4, "4 750000000")


def control_mutations(folder):
    from verify_gateway_origins import control_report, read_records
    from verify_gateway_online import file_digest

    report = control_report(folder, file_digest(folder/"control.json"))
    mode = report["profile"]["mode"]
    records = read_records(folder/"threads.jsonl")
    pid = records[0]["pid"]
    quiet = [dict(ticket=n, threads=None, us=int(line.split()[1] if mode == "inert" else
             line.split()[4].split("=")[1])) for n, line in enumerate((folder/"trace.log").read_text().splitlines())]
    reconcile(records, pid, quiet, control=mode)
    original = copy.deepcopy(records)
    original[-1]["terminal"][0][-1] = original[-2]["start"]
    reject(reconcile, original, pid, quiet, control=mode)
    original = copy.deepcopy(records)
    original[0]["control"]["refs"]["ordinary"] = 99
    images = original[0]["control"]["images"]
    images["99"] = images.pop("1")
    reject(reconcile, original, pid, quiet, control=mode)
    pool = next(t for t in report["census"]["threads"] if t["kind"] == "pool" and t["first"] > 0)
    for ordinal in (4, 999):
        original = copy.deepcopy(records)
        for row in original[1:-1]:
            for entry in row["live"]:
                if entry[:2] == [pool["tid"], pool["born"]]:
                    entry[2] = ordinal
        if ordinal == 4:
            altered = reconcile(original, pid, quiet, control=mode)
            if not any(t["born"] == pool["born"] and t["kind"] == "unknown" for t in altered["threads"]):
                raise AssertionError("inferred origin from module alone")
        else:
            reject(reconcile, original, pid, quiet, control=mode)
    print(folder, "3 damaged controls rejected, distinct image-relative entry remains unknown")


def study_mutations(folder):
    from verify_gateway_recovery_resources import replay
    from verify_gateway_origins import read_records, study_report
    from verify_gateway_online import file_digest

    pin = file_digest(folder/"probe.json")
    result = study_report(folder, pin)
    if result["duration_us"] < result["profile"]["windows"]*60000000 or result["duration_us"] <= result["measured_us"]:
        raise AssertionError("missing full study duration")
    reject(study_report, folder, "0"*64)
    profile = result["profile"]
    records = read_records(folder/"threads.jsonl")
    owners = result["owners"]
    reject(reconcile, records, profile["pid"], result["entries"], owners[1:]+owners[:1])
    reject(reconcile, records, profile["pid"], result["entries"], owners[:-1]+[0])
    rows = (folder/"trace.log").read_text(encoding="ascii").splitlines()
    errors = (folder/"native.err").read_bytes().splitlines()
    patterns = [
        (r"^cr62 owners=.+", "cr62 owners=1/1/2/3/4/5"),
        (r"^cr6 sample=1 us=\d+", "cr6 sample=1 us=1"),
        (r"^pages end 0 \d+", "pages end 0 0"),
        (r"^cr6 sample=0 (.+) heap=\d+/\d+", r"cr6 sample=0 \1 heap=10/9"),
        (r"^cr6 pulse window=1 seq=1$", "cr6 pulse window=1 seq=2"),
        (r"^probe ticket=4 (.+) alloc=\d+/\d+ freed=\d+/\d+ peak=\d+",
         r"probe ticket=4 \1 alloc=1/1 freed=1/1 peak=1"),
    ]
    for pattern, replacement in patterns:
        changed = rows.copy()
        pos = next(i for i, line in enumerate(rows) if re.match(pattern, line))
        changed[pos] = re.sub(pattern, replacement, rows[pos])
        if changed[pos] == rows[pos]:
            raise AssertionError("ineffective mutation")
        reject(replay, profile, iter(changed), iter(errors), iter(()))
    print(folder, "9 damaged studies rejected")


def mutations(folder):
    path = folder/"threads.jsonl"
    records = [json.loads(s) for s in path.read_bytes().splitlines()]
    pid = records[0]["pid"]
    samples = [json.loads(s) for s in (folder/"measured/samples.jsonl").read_bytes().splitlines()]
    quiet = [dict(us=r["us"], ticket=r["ticket"], threads=r["values"]["threads"])
             for r in samples if r["ticket"] >= 0]
    reconcile(records, pid, quiet)
    for key in ("ticket", "pid", "start", "end"):
        original = copy.deepcopy(records)
        original[2][key] = 0
        reject(reconcile, original, pid, quiet)
    for index in range(4):
        original = copy.deepcopy(records)
        original[2]["live"][0][index] = 0
        reject(reconcile, original, pid, quiet)
    for key in ("ordinary", "worker"):
        original = copy.deepcopy(records)
        original[0]["control"]["refs"][key] = 0
        reject(reconcile, original, pid, quiet)
    reject(reconcile, records[:-1], pid, quiet)
    reject(reconcile, records[1:], pid, quiet)
    original = copy.deepcopy(records)
    original[-1]["terminal"].clear()
    reject(reconcile, original, pid, quiet)
    original = copy.deepcopy(records)
    original[1]["live"].append(original[1]["live"][0])
    reject(reconcile, original, pid, quiet)
    original = copy.deepcopy(records)
    original[-2]["exited"][0][-1] = 1
    reject(reconcile, original, pid, quiet)
    original = copy.deepcopy(records)
    original[2]["live"][1][1] += 1
    reject(reconcile, original, pid, quiet)
    original = copy.deepcopy(records)
    original[1]["live"][0][2] = original[0]["control"]["refs"]["worker"]
    reject(reconcile, original, pid, quiet)
    original = copy.deepcopy(records)
    original[0]["created"] -= 3000000000
    reject(reconcile, original, pid, quiet)
    inferred = [v[0] for v in records[1]["live"] if v[3] == "gateway_consumer.exe" or
                v[2] == records[0]["control"]["refs"]["ordinary"]]
    reject(reconcile, records, pid, quiet, inferred+inferred[:1])
    # Reuse a TID within an otherwise valid interval. A genuine successor
    # may inherit the same entry, but it may not precede the old exit.
    if len(quiet) == 8:
        from verify_gateway_origins import process_report
        from verify_gateway_online import file_digest
        smoke = process_report(folder, file_digest(path), file_digest(folder/"measured/run.json"), smoke=True)
        if "qualified" in smoke or not smoke["smoke"] or not smoke["resource_passed"]:
            raise AssertionError("single-process status confused with acceptance")
        refs = records[0]["control"]["refs"]
        tid, born, *_ = next(v for v in records[1]["live"] if v[2] == refs["worker"])
        replacement = records[1]["end"] + 100
        original = copy.deepcopy(records)
        for row in original[2:]:
            for item in row.get("live", []) + row.get("exited", []) + row.get("terminal", []):
                if item[0] == tid:
                    item[1] = replacement
        original[2]["exited"].append([tid, born, replacement-1])
        reconcile(original, pid, quiet)
        original[2]["exited"][-1][-1] = replacement+1
        reject(reconcile, original, pid, quiet)
        print("non-overlapping TID reuse accepted, overlapping lifetime rejected")
    print(folder, "19 damaged lifetime records rejected")


if __name__ == "__main__":
    controls()
    for arg in sys.argv[1:]:
        path = Path(arg)
        if (path/"control.json").is_file():
            control_mutations(path)
        elif (path/"probe.json").is_file():
            study_mutations(path)
        else:
            mutations(path)
    print("CR6.2 controls passed")
