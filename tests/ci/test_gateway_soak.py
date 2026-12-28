# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Change one observation at a time and refresh the digest before replay."""

import json
from pathlib import Path
import shutil
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from verify_gateway_soak import trend_violations, verify
from run_gateway_soak import registration
from verify_gateway_online import file_digest
from verify_gateway_traces import TraceError, require


def reject(directory, reason, smoke=True):
    try:
        verify(directory, smoke)
    except TraceError as error:
        require(reason in str(error), f"unexpected rejection: {error}")
        return
    raise TraceError(f"accepted invalid evidence: {reason}")


def trends():
    profile = registration("Windows", "a"*64, False)
    baseline = dict(private=5900*1024, working_set=9608*1024, threads=5, handles=110,
                    slots=169, heap_allocated=4503287)
    rows = [baseline.copy() for _ in range(profile["waves"])]
    # Later recovery cannot erase a failed same-position growth check.
    for wave, kib in enumerate((5900, 5948, 5976, 6008, 5948), 8):
        rows[wave-1]["private"] = kib*1024
    flat = [baseline]*len(rows)
    require(not trend_violations(profile, [flat], 169), "unexpected stable series rejection")
    errors = trend_violations(profile, [flat, rows], 169)
    require(len(errors) == 1 and errors[0].startswith("tick 2, first failing wave 11: private sustained growth"),
            "failed to detect transient Windows trend")
    # OL5 waves 57–60. Fixed heap and thread counts cannot excuse even
    # exactly 64 KiB of growth. Check the boundary one page below too.
    for last, failures in [(5984, 0), (5988, 18)]:
        series = [dict(baseline, private=5924*1024) for _ in range(profile["waves"])]
        for wave, kib in enumerate((5924, 5960, 5968, last, 5956), 57):
            series[wave-1]["private"] = kib*1024
        errors = trend_violations(profile, [series]*18, 169)
        require(len(errors) == failures and all(
            f"tick {n}, first failing wave 60: private sustained growth" in error
            for n, error in enumerate(errors, 1)), "Windows page growth boundary")
    # A low point late in one wave still belongs in that position's
    # series, even when the following rise stays below the warm-up RSS.
    linux = registration("Linux", "b"*64, False)
    steady = [dict(rss=18256*1024, slots=257, fds=28, threads=5) for _ in range(linux["waves"])]
    late = [row.copy() for row in steady]
    for wave, kib in enumerate((18068, 18132, 18136, 18140), 3):
        late[wave-1]["rss"] = kib*1024
    errors = trend_violations(linux, [steady]*16 + [late, late], 257)
    require(len(errors) == 2 and all(
        f"tick {n}, first failing wave 6: rss sustained growth" in error
        for n, error in enumerate(errors, 17)), "Linux late-position growth")


def controls(source):
    trends()
    verify(source, True)
    reject(source, "invalid policy", False)
    with tempfile.TemporaryDirectory() as location:
        directory = Path(location)/"short"
        shutil.copytree(source, directory)
        folder = directory/"measured"
        trace = folder/"pressure.log"
        samples = folder/"samples.jsonl"
        manifest = folder/"run.json"
        run = json.loads(manifest.read_bytes())
        original = trace.read_bytes().splitlines(keepends=True)
        series = samples.read_bytes().splitlines(keepends=True)
        count = 0

        def check(reason, lines=original, native=series):
            nonlocal count
            trace.write_bytes(b"".join(lines))
            samples.write_bytes(b"".join(native))
            run.update(trace_sha256=file_digest(trace), samples_sha256=file_digest(samples))
            manifest.write_text(json.dumps(run), encoding="ascii")
            if reason:
                reject(directory, reason)
                count += 1
            else:
                verify(directory, True)

        def index(prefix):
            return next(i for i, row in enumerate(original) if row.startswith(prefix))

        def replace(prefix, before, after, reason):
            lines = original.copy()
            i = index(prefix)
            require(before in lines[i], "inactive control")
            lines[i] = lines[i].replace(before, after, 1)
            check(reason, lines)

        check("server start", original[:1]+original)
        check("missing or oversized", original[:-1])
        i = index(b"peer received CAST ")
        check("misdirected receipt", original[:i+1]+original[i:])
        replace(b"rebound ", b"generation=", b"generation=9", "pressure order")
        replace(b"ol4 sample=2 ", b"output=0/", b"output=1/", "pending output")
        replace(b"ol4 sample=2 ", b"observer=8/0", b"observer=8/1", "observer retention")
        if "storage" in json.loads((directory/"policy.json").read_bytes()):
            replace(b"ol4 sample=1 ", b" storage=", b" lost=", "storage ledger")
            replace(b"ol4 sample=2 ", b" storage=", b" storage=999", "storage bounds")
            lines = original.copy()
            j = index(b"ol4 sample=8 ")
            prefix, ledger = lines[j].split(b" storage=")
            a, b, x, y, p, q = map(int, ledger.split(b"/"))
            # A one-byte change in a still-live slot fits the slab, but
            # violates the stable post-warmup requested-byte invariant.
            require(b > 0, "inactive medium class")
            y += 1 if y < b*2048 else -1
            lines[j] = prefix + f" storage={a}/{b}/{x}/{y}/{p}/{q}\n".encode()
            check("storage retention", lines)
        replace(b"ol4 sample=2 ", b"queue=0/", b"queue=1/", "unsettled logical resources")
        replace(b"ol4 sample=2 ", b" ms=", b" ms=9", "clock disagreement")
        replace(b"ol5 reclaimed=", b"witnesses=0", b"witnesses=1", "lifecycle")
        replace(b"drain ", b"forced=0", b"forced=1", "drain outcome")
        replace(b"broadcast-accepted ", b"sequence=1", b"sequence=2", "pressure order")
        replace(b"peer received CAST ", b"peer=1 ", b"peer=8 ", "pressure order")
        replace(b"peer received REPLY G", b"REPLY G", b"REPLY X", "pressure order")
        replace(b"ol4 sample=1 ", b"live=40/", b"live=39/", "logical resources")
        check("sample identity", native=series[:2]+series[3:])
        check("incomplete samples", native=series[:-1])
        i = next(i for i, row in enumerate(series) if json.loads(row)["ticket"] == -1)
        late = series.copy()
        row = json.loads(late[i])
        row["us"] += 126000
        late[i] = json.dumps(row).encode()+b"\n"
        check("periodic gap", native=late)
        # A valid interleaving has handler before the admitted log entry.
        indices = [next(i for i, line in enumerate(original) if line.startswith(stage)
                        and b" request=1 " in line) for stage in (b"admitted ", b"handler ", b"output ")]
        a, b, c = indices
        lines = original.copy()
        lines[min(a, b)], lines[max(a, b)] = original[b], original[a]
        check(None, lines)
        lines[max(a, b)], lines[c] = lines[c], lines[max(a, b)]
        check("pressure order", lines)
        print(f"Rejected {count} invalid OL5 records and smoke promotion. Valid concurrency accepted.")


if __name__ == "__main__":
    controls(Path(sys.argv[1]))
