# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Join Windows send storage lifetimes to OL4 process samples by PID and ticket."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import statistics

from verify_gateway_resources import MIB, PHASES, file_digest, policy, read, replay
from verify_gateway_traces import require

SEGMENTS = {"original": 16*1024, "batched": MIB}
FIELDS = set("ticket pid segment alloc freed bytes released peak pages committed resident "
             "private_pages private_resident heap heap_commit page_size".split())


def check_probe(row: dict, ticket: int, pid: int, size: int) -> None:
    require(row.keys() == FIELDS and all(type(n) is int and n >= 0 for n in row.values()) and
            (row["ticket"], row["pid"], row["segment"]) == (ticket, pid, size), "probe identity")
    count = 4*MIB//size if ticket else 0
    require(row["alloc"] == count and count*size <= row["bytes"] <= count*(size+512) and
            row["peak"] == count, "missing or extra allocations")
    freed = row["freed"]
    require(freed <= count and freed*size <= row["released"] <= min(freed*(size+512), row["bytes"]),
            "invalid release count")
    if ticket % 10 == 1 and row["alloc"] and row["freed"] < count:
        require(row["bytes"]-row["released"] >= (count-freed)*size, "missing held payload")
    else:
        require(freed == count and row["bytes"] == row["released"], "unmatched release")
    require(row["page_size"] == 4096 and row["private_pages"] >= row["private_resident"] > 0 and
            0 <= row["resident"] <= row["committed"] <= row["pages"] <= 2048 and
            row["resident"] <= row["private_resident"] and row["committed"] <= row["private_pages"] and
            (row["pages"] >= 1024 if count else not row["pages"]), "invalid page counts or missing pages")
    require(0 < row["heap"] <= row["heap_commit"] <= 128*MIB, "invalid heap observation")


def verify_probe(folder: Path) -> dict:
    contract = folder.parent/"policy.json"
    profile = read(contract)
    require(profile == policy("Windows", profile["windows"], profile["binary_sha256"]), "diagnostic policy")
    run = replay(folder, profile, contract, profile["warmup"]+profile["windows"])
    meta = read(folder/"probe.json")
    log = folder/"allocations.log"
    require(meta["mode"] == folder.name and meta["sha256"] == file_digest(log), "probe digest")
    size = SEGMENTS[meta["mode"]]
    samples = []
    with log.open(encoding="ascii") as trace, (folder/"samples.jsonl").open(encoding="ascii") as series:
        for line in series:
            sample = json.loads(line)
            if sample["ticket"] < 0:
                continue
            raw = trace.readline(513)
            require(raw.endswith("\n") and re.fullmatch(r"(?:[a-z_]+=\d+ )*[a-z_]+=\d+\n", raw),
                    "invalid allocation record")
            row = {key: int(value) for key, value in (field.split("=") for field in raw.split())}
            require(len(raw.split()) == len(row), "duplicate allocation field")
            ticket = sample["ticket"]
            check_probe(row, ticket, run["pid"], size)
            if ticket % 10 == 1 and ticket < 10*run["rounds"]:
                require(row["freed"] < row["alloc"] and row["committed"] > 0,
                        "did not hold output under pressure")
                held = row
            elif ticket:
                require(row["freed"] == row["alloc"] and row["released"] == row["bytes"], "late release")
                require(all(row[k] == held[k] for k in ("bytes", "pages", "peak")), "changed bulk ledger")
            samples.append(dict(row, **sample["values"]))
        require(not trace.readline(), "extra allocation sample")
    return dict(pid=run["pid"], segment=size, allocations=run["rounds"]*(4*MIB//size),
                samples=samples, workload=run["workload"], begin_ns=run["begin_ns"], end_ns=run["end_ns"])


def describe(rows: list[dict]) -> dict:
    """Pair same-phase observations only. Constant series have no correlation."""
    def span(values):
        return [min(values), max(values)]

    def compare(metric, pages):
        x = [r[metric] for r in rows]
        y = [r[pages]*r["page_size"] for r in rows]
        varying = min(x) != max(x) and min(y) != max(y)
        return dict(process=span(x), overlap=span(y),
                    correlation=round(statistics.correlation(x, y), 4) if varying else None)

    return dict(private=compare("private", "committed"), working_set=compare("working_set", "resident"),
                all_private=compare("private", "private_pages"),
                all_resident=compare("working_set", "private_resident"),
                heap=span([r["heap"] for r in rows]), heap_commit=span([r["heap_commit"] for r in rows]))


def verify_pair(directory: Path) -> dict:
    profile = read(directory/"policy.json")
    pair = {key: verify_probe(directory/key) for key in SEGMENTS}
    require(pair["original"]["end_ns"] < pair["batched"]["begin_ns"], "overlapping attribution runs")
    result = {}
    for key, proof in pair.items():
        # First quiet is ticket 2. Skip both complete warm-up cycles.
        quiet = proof["samples"][10*profile["warmup"]+2:-1:2]
        require(len(quiet) == 5*profile["windows"], "missing diagnostic boundaries")
        result[key] = dict(pid=proof["pid"], allocations=proof["allocations"], segment=proof["segment"],
                           phases={p: describe(quiet[i::5]) for i, p in enumerate(PHASES)})
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--evidence-dir", type=Path, required=True)
    directory = parser.parse_args().evidence_dir
    print(json.dumps(verify_pair(directory), indent=2))
