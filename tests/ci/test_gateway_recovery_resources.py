# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""CR6.1 diagnostic and release boundaries, runnable without a build."""

import argparse
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2]/"tools"))
from verify_gateway_traces import TraceError
from verify_gateway_client_endurance import storage_record
from verify_gateway_recovery_resources import allocation, linux_maps, replay, verify


def reject(fn, *args):
    try:
        fn(*args)
    except TraceError:
        return
    raise AssertionError(f"unexpected acceptance of {args}")


def controls():
    valid = " store=20/20/20971520/20971520/10485760/5/12582912/12582912"
    storage_record(valid, 4, True)
    storage_record(" store=0/0/0/0/0/0/0/0", 0, True)
    for index, value in enumerate((21, 19, 1, 1, 0, 129, 67108865, 1)):
        fields = valid[7:].split("/")
        fields[index] = str(value)
        reject(storage_record, " store="+"/".join(fields), 4, True)
    reject(storage_record, valid, 6, True)
    reject(storage_record, valid, 3, True)
    reject(storage_record, " store=1/1/4194304/4194304/4194304/1/4194304/4194304", 4, True)
    reject(storage_record, " store=3/3/2/2/1/1/65536/65536", 1, True)
    reject(storage_record, " store=3/3/9/9/2/1/65536/65536", 1, True)
    reject(storage_record, valid, 4, False)
    reject(storage_record, "", 4, True)
    stage = "probe ticket=4 pid=9 alloc=2/8388608 freed=2/8388608 peak=4194304"
    allocation(stage, 4, 9)
    for old, new in (("ticket=4", "ticket=5"), ("pid=9", "pid=8"), ("freed=2", "freed=1"),
                     ("freed=2/8388608", "freed=2/524288"), ("peak=4194304", "peak=0")):
        reject(allocation, stage.replace(old, new), 4, 9)
    reject(allocation, stage.replace("ticket=4", "ticket=3"), 3, 9)
    fields = "Rss: 8 kB\nPrivate_Dirty: 4 kB\nAnonymous: 4 kB\n"
    maps = "1000-3000 rw-p 00000000 00:00 0 [heap]\n"+fields+"4000-6000 rw-p 00000000 00:00 0\n"+fields
    result = linux_maps(maps.splitlines())
    if (result["rss"], result["heap"], result["unnamed"], result["anonymous"], result["dirty"]) != (
            16384, 8192, 8192, 8192, 8192):
        raise AssertionError("smaps partitions")
    reject(linux_maps, maps.replace("Rss: 8", "Rss: 12").splitlines())
    reject(linux_maps, maps.replace("Private_Dirty: 4 kB", "").splitlines())
    reject(linux_maps, maps.replace("4000-6000", "2000-4000").splitlines())


def diagnostic_controls(path):
    profile = verify(path)["profile"]
    rows = (path/"trace.log").read_text(encoding="utf-8").splitlines()
    errors = (path/"native.err").read_bytes().splitlines()
    maps = (path/"maps.jsonl").read_bytes().splitlines()
    count = 0

    def corrupt(log=rows, err=errors, data=maps, config=profile):
        nonlocal count
        reject(replay, config, iter(log), iter(err), iter(data))
        count += 1

    def replace(prefix, field, value):
        i = next(i for i, line in enumerate(rows) if line.startswith(prefix))
        altered = re.sub(field, value, rows[i], count=1)
        if altered == rows[i]:
            raise AssertionError("ineffective mutation")
        corrupt(rows[:i]+[altered]+rows[i+1:])

    corrupt(rows[:-1])
    corrupt(err=errors[1:])
    corrupt(config=dict(profile, storage=not profile["storage"]))
    replace("probe ticket=4 ", r"freed=\d+", "freed=0")
    replace("probe ticket=4 ", r"alloc=.*", "alloc=1/262144 freed=1/262144 peak=262144")
    replace("probe ticket=5 ", r"pid=\d+", "pid=0")
    replace("cr6 sample=1 ", r"us=\d+", "us=1")
    replace("cr6 sample=20 ", r"us=\d+", "us=999999999")
    previous = next(line for line in rows if line.startswith("cr6 sample=5 "))
    fifth_us = int(re.search(r"us=(\d+)", previous)[1])
    replace("cr6 sample=6 ", r"us=\d+", f"us={fifth_us+1}")
    final = profile["windows"]*20+1
    penultimate = next(line for line in rows if line.startswith(f"cr6 sample={final-1} "))
    previous = re.search(r"us=(\d+)", penultimate)[1]
    for us in (previous, "999999999999"):
        replace(f"cr6 sample={final} ", r"us=\d+", f"us={us}")
    if profile["storage"]:
        replace("probe ticket=4 ", r"alloc=.*", "alloc=1000/300000000 freed=1000/300000000 peak=200000000")
    if profile["system"] == "Windows":
        replace("pages begin 1 ", "4096", "8192")
        replace("pages begin 0 ", r"4096 1 1 ", "4096 1 2 ")
        replace("pages range ", r"range \d+", "range 0")
        replace("pages end 0 ", r"end 0 \d+", "end 0 0")
        replace("pages begin 2 ", r"4096 1 .*", "4096 1 1 2 3 4 5")
    else:
        replace("arena ticket=4 ", r"used=\d+", "used=0")
        corrupt(data=maps[1:])
        corrupt(data=maps + maps[-1:])
        for field in ("pid", "rss", "threads", "unnamed_size"):
            row = json.loads(maps[4])
            row[field] = 0
            corrupt(data=maps[:4]+[json.dumps(row).encode()]+maps[5:])
    print(path, count, "corrupt diagnostics rejected")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("captures", nargs="*", type=Path)
    args = parser.parse_args()
    controls()
    for capture in args.captures:
        diagnostic_controls(capture)
    print("CR6.1 resource controls passed.")
