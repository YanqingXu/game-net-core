# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""OL4.1 allocation matching and unchanged OL4 rejection boundaries."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import shutil
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from verify_gateway_allocations import SEGMENTS, check_probe, verify_pair, verify_probe
from verify_gateway_resources import check_series, file_digest, policy
from verify_gateway_traces import TraceError, require


def reject(reason, func, *args):
    try:
        func(*args)
    except TraceError as error:
        require(reason in str(error), str(error))
    else:
        raise TraceError(f"missed {reason}")


def test_attribution():
    original = policy("Windows", 12, "a"*64)
    for name, kib in (("private", [1692, 1704, 2700, 2900]), ("working_set", [5268, 5308, 5316, 5384])):
        reject("sustained growth", check_series, original, name, [n*1024 for n in kib], kib[0]*1024)
    require(original["warmup"] == 2 and original["period_ms"] == 250 and original["jitter_ms"] == 125,
            "sampling drift")
    for size in (16384, 1048576):
        count = 4194304//size
        total = (size+40)*count
        held = dict(ticket=1, pid=123, segment=size, alloc=count, freed=1, bytes=total, released=size+40,
                    peak=count, pages=1028, committed=980, resident=967, private_pages=1472,
                    private_resident=1440, heap=234567, heap_commit=1245184, page_size=4096)
        quiet = dict(held, ticket=2, freed=count, released=total, committed=125, resident=32)
        check_probe(held, 1, 123, size)
        check_probe(quiet, 2, 123, size)
        for change, reason in ((dict(ticket=3), "identity"), (dict(pid=111), "identity"),
                               (dict(alloc=count-1), "allocations"), (dict(freed=count+1), "release"),
                               (dict(released=total-1), "release"), (dict(committed=0), "pages"),
                               (dict(segment=1), "identity"), (dict(heap_commit=0), "heap")):
            reject(reason, check_probe, dict(quiet, **change), 2, 123, size)
    print("OL4.1 allocation and original trend controls passed")


def verify_controls(directory: Path):
    result = verify_pair(directory)
    with tempfile.TemporaryDirectory() as tmp:
        parent = Path(tmp)
        shutil.copyfile(directory/"policy.json", parent/"policy.json")
        for mode in SEGMENTS:
            folder = parent/mode
            shutil.copytree(directory/mode, folder)
            log = folder/"allocations.log"
            original = log.read_text(encoding="ascii").splitlines()

            def mutate(rows, reason):
                require(rows != original, "inactive allocation control")
                log.write_text("\n".join(rows)+"\n", encoding="ascii")
                (folder/"probe.json").write_text(json.dumps(dict(mode=mode, sha256=file_digest(log))),
                                                 encoding="ascii")
                reject(reason, verify_probe, folder)

            mutate(original[:2]+original[3:], "identity")
            mutate(original+[original[-1]], "extra allocation")
            for key, reason in (("freed", "release"), ("released", "release"),
                                ("pages", "pages"), ("heap_commit", "heap")):
                rows = original.copy()
                rows[2] = re.sub(rf" {key}=\d+", f" {key}=0", rows[2])
                mutate(rows, reason)
            log.write_bytes(b"")
            reject("probe digest", verify_probe, folder)
    print("Both allocation traces rejected missing, duplicated and contradictory data")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", nargs="?", type=Path)
    args = parser.parse_args()
    test_attribution()
    if args.directory:
        verify_controls(args.directory)
