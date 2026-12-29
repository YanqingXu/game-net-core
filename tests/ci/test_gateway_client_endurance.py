# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Corrupt copies of CR6 evidence to exercise semantic rejection and capture identity."""

import argparse
import json
from pathlib import Path
import re
import shutil
import sys
import tempfile
import xml.etree.ElementTree as ET

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from verify_gateway_client_endurance import check_window, evaluate, trends, verify
from verify_gateway_client_acceptance import short_suite
from verify_gateway_client import consumer_binary
from verify_gateway_online import file_digest
from verify_gateway_traces import TraceError, require


def controls(source: Path) -> int:
    require(verify(source, smoke=True)["windows"] == 1, "need an actual smoke window")
    rejected = 0

    def reject(action, label):
        nonlocal rejected
        try:
            action()
        except TraceError:
            rejected += 1
            return
        raise AssertionError(f"CR6 accepted {label}")

    reject(lambda: verify(source), "smoke promotion")
    with tempfile.TemporaryDirectory(prefix="cr6-controls-") as tmp:
        copy = Path(tmp)/"evidence"
        shutil.copytree(source, copy)
        folder = copy/"measured"
        run = folder/"run.json"
        original = json.loads(run.read_bytes())
        digest = file_digest(run)
        verify(copy, smoke=True, run_sha256=digest)
        reject(lambda: verify(copy, smoke=True, run_sha256="0"*64), "different original run")

        def rewrite(name, field, lines, label, *, late=False):
            target = folder/name
            data = target.read_bytes()
            target.write_bytes(b"".join(lines))
            require(data != target.read_bytes(), "ineffective mutation")
            run.write_text(json.dumps({**original, field: file_digest(target)}), encoding="utf-8")
            reject(lambda: verify(copy, smoke=True), label)
            if late:
                failed = evaluate(copy, smoke=True)
                require(not failed["passed"] and failed["late_samples"] == 1 and failed["windows"] == 1,
                        "late sample should fail with a complete window report")
            target.write_bytes(data)
            run.write_text(json.dumps(original), encoding="utf-8")

        rows = (folder/"pressure.log").read_bytes().splitlines(keepends=True)

        def change(lines, label):
            rewrite("pressure.log", "trace_sha256", lines, label)

        if "stage_storage" in json.loads((copy/"policy.json").read_bytes()):
            i = next(i for i, row in enumerate(rows) if row.startswith(b"cr6 sample=4 "))
            suffix = re.search(rb" store=[\d/]+", rows[i])[0]
            for field in range(8):
                fields = suffix[7:].split(b"/")
                fields[field] = b"0"
                change(rows[:i]+[rows[i].replace(suffix, b" store="+b"/".join(fields))]+rows[i+1:],
                       ("unsettled stage", field))
            change(rows[:i]+[rows[i].replace(suffix, b"")]+rows[i+1:], "missing storage")
            for ticket in (0, 6, 7):
                j = next(j for j, row in enumerate(rows) if row.startswith(f"cr6 sample={ticket} ".encode()))
                change(rows[:j]+[re.sub(rb" store=[\d/]+", suffix, rows[j])]+rows[j+1:], "unexpected storage")

        for prefix in (b"cr6 start ", b"cr6 path ", b"cr6 sent ", b"cr6 received ", b"cr6 sample=",
                       b"cr2 lost ", b"cr3 finished ", b"cr4 reclaimed ", b"cr5 stale ", b"cr5 fresh ",
                       b"cr5 independent ", b"cr6 released ", b"cr6 finished "):
            i = next(i for i, row in enumerate(rows) if row.startswith(prefix))
            change(rows[:i]+rows[i+1:], ("missing", prefix))
            change(rows[:i]+[rows[i]]+rows[i:], ("duplicate", prefix))

        for prefix, old, new in ((b"cr6 up ", b"epoch=1", b"epoch=2"),
                                 (b"bound ", b"generation=1", b"generation=2"),
                                 (b"cr6 pulse ", b"window=1", b"window=2"),
                                 (b"cr6 case ", b"stage=1", b"stage=2"),
                                 (b"cr5 stale ", b"instance=1", b"instance=2"),
                                 (b"cr6 released ", b"nodes=0", b"nodes=1")):
            i = next(i for i, row in enumerate(rows) if row.startswith(prefix))
            change(rows[:i]+[rows[i].replace(old, new)]+rows[i+1:], prefix)
        for a, b in ((b"cr5 stale ", b"cr5 fresh "), (b"cr6 sent ", b"cr6 received "),
                     (b"cr2 start ", b"cr2 finished "), (b"cr6 sample=1 ", b"cr6 sample=2 ")):
            i, j = [next(i for i, row in enumerate(rows) if row.startswith(prefix)) for prefix in (a, b)]
            altered = rows.copy()
            altered[i], altered[j] = altered[j], altered[i]
            change(altered, (a, b))
        start = next(i for i, line in enumerate(rows) if line.startswith(b"cr6 pulse "))
        for move, target, offset in ((b"read transport=2 ", b"cr6 sent player=alice ", 0),
                                     (b"cr6 sent player=bob ", b"cr6 received player=alice ", 1)):
            changed = rows.copy()
            moved = changed.pop(next(i for i in range(start, len(rows)) if rows[i].startswith(move)))
            changed.insert(next(i for i in range(start, len(changed)) if changed[i].startswith(target))+offset, moved)
            change(changed, move)
        early = [re.sub(rb"activity=\d+", b"activity=400", line) if line.startswith(b"cr6 command ") and
                 re.search(rb" request=[34] ", line) else line for line in rows]
        change(early, "activity before recovery")
        # Both M commands can be admitted before L runs, or handler 1
        # may log before admission 1. M itself cannot re-enter admission.
        adjusted = rows.copy()
        def place(stage, request, before):
            row = adjusted.pop(next(i for i in range(start, len(adjusted))
                                    if adjusted[i].startswith(stage) and request in adjusted[i]))
            adjusted.insert(next(i for i in range(start, len(adjusted))
                                 if adjusted[i].startswith(b"admitted ") and before in adjusted[i]), row)

        place(b"handler ", b" request=1 ", b" request=1 ")
        place(b"output ", b" request=1 ", b" request=2 ")
        change(adjusted, "nested management output")
        c = re.search(rb" c=(\d+) ", next(line for line in rows if line.startswith(b"cr6 path ")))[1]
        other = re.search(rb" c=(\d+) ", next(line for line in rows if line.startswith(b"cr1 path ")))[1]
        change([line.replace(b"thread="+other, b"thread="+c).replace(b" c="+other, b" c="+c)
                if line.startswith(b"cr1 ") else line for line in rows], "owner collision")
        errors = (folder/"native.err").read_bytes().splitlines(keepends=True)
        rewrite("native.err", "stderr_sha256", errors[1:], "missing native boundary")
        rewrite("native.err", "stderr_sha256", errors+[b"unexpected\n"], "unexpected diagnostic")
        samples = (folder/"samples.jsonl").read_bytes().splitlines(keepends=True)
        for key in ("seq", "ticket", "pid", "us", "values"):
            row = json.loads(samples[1])
            row[key] = -2 if key != "values" else {**row[key], "threads": 0}
            rewrite("samples.jsonl", "samples_sha256", samples[:1]+[json.dumps(row).encode()+b"\n"]+samples[2:], key)
        rewrite("samples.jsonl", "samples_sha256", samples[:-1], "missing terminal observation")
        for i, (sample, following) in enumerate(zip(samples, samples[1:])):
            row = json.loads(sample)
            if row["ticket"] == -1 and json.loads(following)["us"] > row["us"] + 150_000:
                row["us"] += 150_000
                rewrite("samples.jsonl", "samples_sha256", samples[:i]+[json.dumps(row).encode()+b"\n"]+samples[i+1:],
                        "late periodic observation", late=True)
                break
        else:
            raise AssertionError("missing injection interval")
        wrong_mask = {**json.loads(samples[1]), "affinity": 1}
        rewrite("samples.jsonl", "samples_sha256",
                samples[:1]+[json.dumps(wrong_mask).encode()+b"\n"]+samples[2:], "undeclared or wrong CPU mask")
        policy = json.loads((copy/"policy.json").read_bytes())
        if "windows_manifest_sha256" in policy:
            manifest = copy/"application.xml"
            saved = manifest.read_bytes()
            manifest.write_bytes(saved.replace(b"SegmentHeap", b"UnknownHeap"))
            require(saved != manifest.read_bytes(), "missing manifest declaration")
            reject(lambda: verify(copy, smoke=True), "wrong Windows application manifest")
            manifest.write_bytes(saved)
        full = {**policy, "smoke": False, "window_ms": 60000}
        slots = [(t, t) for t in range(0, 60_000_001, 3_000_000)]
        check_window(slots, full)
        reject(lambda: check_window(slots[:-1]+[(59_999_999, 60_000_000)], full), "shortened window")
        reject(lambda: check_window(slots[:7]+[(18_000_001, 21_000_000)]+slots[8:], full), "idle padding")
        name = "private" if policy["system"] == "Windows" else "rss"
        for series in ([0, 1, 2, 65536, 0, 0], [0, 1, 1, 1, 1 << 20, 0], [0, 0, 0, 0, 0, 20 << 20]):
            reject(lambda: trends(policy, name, [0] + [v for v in series for _ in range(10)]), "resource growth")
        trends(policy, name, [0] + [v for v in [0, 1, 2, 65535, 0, 0] for _ in range(10)])
        steps = [6]+[v for n in (6, 6.5, 7, 7.5, 6, 6) for v in [int(n), int(n+.5)]*5]
        reject(lambda: trends({**policy, "allowance": {"threads": 2}}, "threads", steps),
               "strict growth in half-step medians")
    return rejected


def cross_window(source: Path, anchor: str) -> None:
    # Exercise a complete payload substitution with intact outer window
    # labels. Never move or rewrite the original evidence.
    require(evaluate(source, run_sha256=anchor)["windows"] == 60, "need an actual formal run")
    with tempfile.TemporaryDirectory(prefix="cr6-replay-") as tmp:
        copy = Path(tmp)/"evidence"
        shutil.copytree(source, copy, ignore=shutil.ignore_patterns("pressure.log"))
        trace = copy/"measured/pressure.log"
        manifest = trace.with_name("run.json")
        original = json.loads(manifest.read_bytes())
        with (source/"measured/pressure.log").open("rb") as stream:
            bodies = []
            for window in (1, 2):
                tag = f"window={window} stage=1".encode()
                while True:
                    row = stream.readline(513)
                    require(row and len(row) <= 512, "missing case")
                    if row.rstrip() == b"cr6 case " + tag:
                        break
                start = stream.tell()
                for _ in range(513):
                    end = stream.tell()
                    if stream.readline(513).startswith(b"cr6 done " + tag + b" "):
                        break
                else:
                    raise AssertionError("oversize CR1")
                bodies.append((start, end))
            (a, b), (c, d) = bodies
            stream.seek(a)
            first = stream.read(b-a)
            stream.seek(c)
            second = stream.read(d-c)
            require(first != second, "expected distinct CR1 traces")
            for replacement, pin, reason in (
                (first, None, "reused a prior window's scenario"),
                (second, anchor, "run manifest changed after capture"),
            ):
                stream.seek(0)
                with trace.open("wb") as target:
                    target.write(stream.read(a))
                    target.write(replacement)
                    stream.seek(b)
                    target.write(stream.read(c-b))
                    target.write(first)
                    stream.seek(d)
                    shutil.copyfileobj(stream, target)
                manifest.write_text(json.dumps({**original, "trace_sha256": file_digest(trace)}), encoding="utf-8")
                try:
                    evaluate(copy, run_sha256=pin)
                except TraceError as exc:
                    require(str(exc) == reason, f"unexpected failure {exc}")
                else:
                    raise AssertionError(f"CR6 accepted substitution, expected {reason}")


def short_controls(source: Path) -> None:
    gw = source/"gw50"
    binary = consumer_binary(gw/"inventory.json")
    digest = json.loads((gw/"start.json").read_bytes())["binary_sha256"]
    short_suite(source, digest, binary)
    with tempfile.TemporaryDirectory(prefix="cr6-short-") as tmp:
        copy = Path(tmp)
        shutil.copytree(gw, copy/"gw50")
        shutil.copytree(source/"short", copy/"short")
        target = copy/"gw50/round-002.xml"
        errors = []
        for xml, field, value in (("round-001.xml", "timestamp", "2000-01-01T00:00:00"),
                                  ("round-001.xml", "prefix", "\n"),
                                  ("round-002.xml", "disabled", "1")):
            tree = ET.parse(gw/xml)
            if field == "prefix":
                output = tree.find(".//testcase[@name='gateway.owners']/system-out")
                output.text = value + output.text
            else:
                tree.getroot().set(field, value)
            tree.write(target, encoding="utf-8", xml_declaration=True)
            require(file_digest(target) != file_digest(gw/xml), "ineffective XML mutation")
            try:
                short_suite(copy, digest, binary)
            except TraceError:
                continue
            errors.append(field)
        require(not errors, f"accepted invalid GW rounds {errors}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--formal-sha256", help="test formal windows against the retained run digest")
    mode.add_argument("--short-suite", action="store_true", help="test the 50-round GW and CR archives")
    args = parser.parse_args()
    if args.short_suite:
        short_controls(args.source)
        print("CR6 rejected repeated GW payloads and disabled tests. Covered timestamp, prefix and disabled count.")
    elif args.formal_sha256 is not None:
        cross_window(args.source, args.formal_sha256)
        print("CR6 rejected a duplicate scenario and a cross-window exchange.")
    else:
        print(f"CR6 rejected {controls(args.source)} inconsistent records, archives and trends.")
