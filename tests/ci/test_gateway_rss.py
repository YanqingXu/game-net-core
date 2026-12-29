# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Diagnostic only. Rehashing cannot repair contradictory RSS observations."""

import copy
import json
from pathlib import Path
import re
import shutil
import sys
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[2]/"tools"))
from run_gateway_client_endurance import configuration
from verify_gateway_online import file_digest
from verify_gateway_rss import check_series, labels, replay, region, runtime, trace
from verify_gateway_traces import TraceError


def reject(fn, *args):
    try:
        fn(*args)
    except TraceError:
        return
    raise AssertionError("accepted damaged " + fn.__name__)


def controls():
    if region(0x100000000000, 0x100000002000, "", True) != "shadow_meta":
        raise AssertionError("shadow range")
    if region(0x100000000000, 0x100000002000, "", False) != "other":
        raise AssertionError("unrelated mapping in plain process")
    reject(region, 0x100000000000, 0x100000002000, "[anon:cr63-stage]", True)
    reject(region, 0x300000000000, 0x380000001000, "", True)
    reject(region, 2, 1, "", False)
    with TemporaryDirectory() as tmp:
        folder = Path(tmp)
        (folder/"GameNetCoreConfig.cmake").touch()
        flags = ("RECOVERY_PROBE", "ALLOCATION_PROBE", "PAGE_PROBE", "PAGE_PROBE_SHORT", "SOAK_STORAGE")
        config = "".join(f"GATEWAY_{key}:BOOL=OFF\n" for key in flags)
        config += f"GameNetCore_DIR:PATH={folder}\nGATEWAY_RECOVERY_STORAGE:BOOL=ON\n"
        cache = folder/"CMakeCache.txt"
        cache.write_text(config+"GATEWAY_RSS_PROBE:BOOL=OFF\n", encoding="utf-8")
        configuration(folder)
        cache.write_text(config+"GATEWAY_RSS_PROBE:BOOL=ON\n", encoding="utf-8")
        reject(configuration, folder)


def rehashed(path, name, changed):
    with TemporaryDirectory() as tmp:
        folder = Path(tmp)
        manifest = json.loads((path/"probe.json").read_bytes())
        for target in manifest["files"]:
            shutil.copyfile(path/target, folder/target)
        (folder/name).write_bytes(changed)
        digest = file_digest(folder/name)
        if digest == manifest["files"][name]:
            raise AssertionError("ineffective mutation")
        manifest["files"][name] = digest
        index = folder/"probe.json"
        index.write_text(json.dumps(manifest))
        reject(replay, folder, file_digest(index))


def mutations(path, digest):
    actual = replay(path, digest)
    reject(replay, path, "0"*64)
    pid = actual["pid"]
    series = [json.loads(s) for s in (path/"rss.jsonl").read_bytes().splitlines()]
    args = (pid, actual["tsan"], actual["stage"]["mapped"])
    check_series(series, *args)
    reject(check_series, series[:-1], *args)
    reject(check_series, series[1:], *args)
    reject(check_series, list(reversed(series)), *args)
    reject(check_series, [v for v in series if v["tag"] != "wave2"], *args)
    reject(check_series, [v for v in series if v["tag"] != "held"], *args)
    for key in ("pid", "seq", "us", "rss", "stage", "mapped", "other", "shadow_meta"):
        altered = copy.deepcopy(series)
        held = next(v for v in altered if v["tag"] == "held")
        held[key] += 90_000_000 if key == "us" else 4096
        reject(check_series, altered, *args)
    altered = copy.deepcopy(series)
    held = next(v for v in altered if v["tag"] == "held")
    held["stage"] = held["mapped"]+4096
    held["rss"] = sum(held[k] for k in ("stage", "shadow_meta", "other"))
    reject(check_series, altered, *args)
    reject(check_series, series, pid, not args[1], args[2])
    altered = copy.deepcopy(series)
    first = next(v["seq"] for v in altered if v["tag"] == "poll")
    altered[first]["us"] = altered[first-1]["end"]+1
    reject(check_series, altered, *args)
    altered = [dict(v) for v in series if v["tag"] != "poll" or v["seq"] == first]
    for i, row in enumerate(altered):
        row["seq"] = i
    reject(check_series, altered, *args)
    lines = (path/"trace.log").read_text().splitlines()
    for tag, target in [("held", "cr4 client-exit"), ("drained1", "cr4 step=1.quiet"),
                        ("drained2", "cr4 step=stop"), ("wave1", "cr4 step=1.batch")]:
        moved = lines.copy()
        moved.remove("cr63 point="+tag)
        moved.insert(moved.index(target)+1, "cr63 point="+tag)
        reject(list, labels(iter(moved)))
    for before, after in [("held", "t4"), ("t5", "t6")]:
        altered = copy.deepcopy(series)
        anchors = {r["tag"]: r for r in altered}
        anchors[before]["end"] = anchors[after]["us"]-1
        reject(check_series, altered, *args)
    errors = (path/"native.err").read_bytes().splitlines()
    late = [re.sub(r"(?<= us=)\d+", lambda m: str(int(m[0])+90_000_000), row)
            if row.startswith("cr6 sample=") else row for row in lines]
    reject(trace, labels(iter(late)), iter(errors), pid, actual["tsan"])
    shifted = [dict(v, us=v["us"]+500000, end=v["end"]+500000) for v in series]
    rehashed(path, "rss.jsonl", b"".join(json.dumps(v).encode()+b"\n" for v in shifted))
    corrupt = re.sub(rb"(cr6 sample=4 .* store=\d+/)\d+", rb"\g<1>0", (path/"trace.log").read_bytes())
    rehashed(path, "trace.log", corrupt)
    if actual["tsan"]:
        original = (path/"runtime.log").read_text()
        rows = original.splitlines(keepends=True)
        rows[-1] = re.sub(r" \d+s ", " 89s ", rows[-1], count=1)
        rehashed(path, "runtime.log", "".join(rows).encode())
        profile = json.loads((path/"probe.json").read_bytes())
        with TemporaryDirectory() as tmp:
            for invalid in (original.splitlines()[2]+"\n", re.sub(r"shadow:\d+", "shadow:9999", original),
                            original.replace(" 0s ", " 91s ", 1)):
                if invalid == original:
                    raise AssertionError("ineffective profile mutation")
                (Path(tmp)/"runtime.log").write_text(invalid)
                reject(runtime, Path(tmp), profile)
    print(path, "RSS counterexamples rejected")


if __name__ == "__main__":
    controls()
    for arg in sys.argv[1:]:
        p = Path(arg)
        mutations(p, (p.parent/(p.name+".sha256")).read_text().split()[0])
    print("CR6.3 RSS controls passed")
