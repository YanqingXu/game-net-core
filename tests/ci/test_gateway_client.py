# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Replay the real CR1 process. A valid final line cannot hide earlier failures."""

import copy
import json
from pathlib import Path
import re
import shutil
import sys
import tempfile
import xml.etree.ElementTree as ET

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from verify_gateway_client import verify_client, verify_evidence
from verify_gateway_online import file_digest
from verify_gateway_traces import TraceError, require


def controls(text: str, pid: int) -> int:
    verify_client(text, pid)
    rows = text.splitlines()

    def locate(prefix: str) -> int:
        return next(i for i, row in enumerate(rows) if row.startswith(prefix))

    # M's submit can wake L before M records admission. Both must precede output.
    admission, handler, output = map(locate, ("admitted ", "handler ", "output "))
    require(" request=1 " in rows[admission] and " request=1 " in rows[handler], "bad test input")
    for offset in (0, 1):
        changed = rows.copy()
        changed.remove(rows[handler])
        changed.insert(changed.index(rows[admission]) + offset, rows[handler])
        verify_client("\n".join(changed), pid)

    rejected = 0

    def reject(name: str, changed: list[str]) -> None:
        nonlocal rejected
        require(changed != rows and changed[-1] == rows[-1], f"ineffective control {name}")
        try:
            verify_client("\n".join(changed), pid)
        except TraceError:
            rejected += 1
            return
        raise AssertionError(f"CR1 accepted {name}")

    def replace(name: str, prefix: str, pattern: str, replacement: str) -> None:
        changed = rows.copy()
        i = locate(prefix)
        changed[i] = re.sub(pattern, replacement, changed[i], count=1)
        reject(name, changed)

    for name, prefix, pattern, replacement in (
        ("stale epoch", "cr1 received player=alice epoch=1 frame=3 ", "epoch=1", "epoch=2"),
        ("wrong player", "cr1 received player=bob epoch=1 frame=3 ", "ECHO bob/", "ECHO alice/"),
        ("wrong sequence", "cr1 received player=alice epoch=1 frame=3 ", "/1/2$", "/1/1"),
        ("wrong binding", "output ", r"generation=\d+", "generation=0"),
        ("wrong owner", "handler ", r"thread=\d+", "thread=99999999999999999999999"),
        ("wrong port", "cr1 accepted ", r"port=\d+", "port=0"),
        ("wrong source", "cr1 command ", r"request=\d+", "request=5"),
        ("wrong heartbeat", "cr1 command ", "activity=100", "activity=0"),
        ("truncated frame", "cr1 received ", r"bytes=\d+", "bytes=1"),
        ("changed cast", "cr1 received player=bob epoch=1 frame=4 ", "CAST alice/", "CAST bob/"),
        ("wrong close", "cr1 closed ", "GracefulShutdown", "ForcedShutdown"),
        ("residual timer", "cr1 quiet ", "timers=0", "timers=1"),
        ("residual client", "cr1 released ", "nodes=0", "nodes=1"),
        ("stop before retirement", "stop admitted ", "live=0", "live=1"),
        ("reserved bytes", "budget final ", "bytes=0", "bytes=10"),
        ("missing worker", "drain observers=", "workerExits=2", "workerExits=1"),
    ):
        replace(name, prefix, pattern, replacement)

    for prefix in ("cr1 received player=bob epoch=1 frame=4 ", "broadcast-accepted ",
                   "cr1 closed ", "peer-eof ", "online live=0 ", "send-accepted ",
                   "cr1 quiet ", "logic accepted=", "stop admitted "):
        i = locate(prefix)
        reject("missing " + prefix, rows[:i] + rows[i+1:])
        reject("duplicate " + prefix, rows[:i] + [rows[i]] + rows[i:])

    for name, source, target in (
        ("business before confirmation", "cr1 sent player=alice epoch=1 frame=2 ",
         "cr1 received player=alice epoch=1 frame=1 "),
        ("output before handler", "output ", "handler "),
        ("terminal before disconnect", "cr1 closed player=alice ", "cr1 down player=alice "),
        ("stop before zero online", "stop admitted ", "online live=0 "),
        ("cast before C send", "cr1 received player=bob epoch=1 frame=4 ", "cr1 sent player=alice epoch=1 frame=4 "),
        ("read before N accept", "read transport=1 ", "cr1 accepted transport=1 "),
    ):
        changed = rows.copy()
        value = changed.pop(locate(source))
        changed.insert(changed.index(rows[locate(target)]), value)
        reject(name, changed)
    for prefix in ("handler ", "output ", "admitted "):
        changed = rows.copy()
        i, j = [k for k, row in enumerate(rows) if row.startswith(prefix)][:2]
        changed[i], changed[j] = changed[j], changed[i]
        reject("reversed " + prefix, changed)
    for prefix in ("read transport=1 ", "send-accepted "):
        changed = rows.copy()
        value = changed.pop(locate(prefix))
        changed.insert(changed.index(rows[locate("online live=2 ")]), value)
        reject("late " + prefix, changed)
    # Preserve the byte totals but place a request read after its M command.
    changed = rows.copy()
    i = next(k for k, line in enumerate(rows) if k > locate("session clock=100ms") and line.startswith("read "))
    value = changed.pop(i)
    changed.insert(changed.index(rows[locate("cr1 quiet frames=2 ")]), value)
    reject("late command read", changed)
    return rejected


def archive_controls(directory: Path, mode: str = "CR1", verify=verify_evidence) -> int:
    # Never edit the original. Replay a contradictory suite, a false inventory
    # and a byte-for-byte copy masquerading as a second process.
    with tempfile.TemporaryDirectory(prefix=f"{mode.lower()}-controls-") as tmp:
        sample = Path(tmp)
        for name in ("inventory.json", "verified.json", "001.log", "junit.xml"):
            shutil.copyfile(directory / name, sample / name)
        diagnostics = mode in ("CR2", "CR3", "CR4", "CR5")
        if diagnostics:
            shutil.copyfile(directory / "001.err", sample / "001.err")
        suite = ET.parse(sample / "junit.xml")
        root = suite.getroot()
        for extra in root.findall("testcase")[1:]:
            root.remove(extra)
        root.set("tests", "1")
        data = json.loads((sample / "verified.json").read_text(encoding="utf-8"))
        data.update(rounds=1, runs=data["runs"][:1])

        def replay(invalid: str = "") -> None:
            suite.write(sample / "junit.xml", encoding="utf-8")
            (sample / "verified.json").write_text(json.dumps(data), encoding="utf-8")
            try:
                verify(sample)
            except TraceError:
                if invalid:
                    return
                raise
            require(not invalid, f"{mode} accepted {invalid}")

        replay()
        if diagnostics:
            (sample / "001.err").write_bytes(b"" if mode == "CR2" else b"unexpected diagnostic\n")
            replay("changed native diagnostics")
            first = data["runs"][0]
            original = first["stderr_sha256"]
            first["stderr_sha256"] = file_digest(sample / "001.err")
            replay("inconsistent diagnostic content with matching hash")
            first["stderr_sha256"] = original
            shutil.copyfile(directory / "001.err", sample / "001.err")
            original_time = root[0].get("time")
            too_short = {"CR2": "0.010000", "CR5": "0.549999"}.get(mode, "0.000000")
            for invalid in ("NaN", too_short):
                root[0].set("time", invalid)
                replay("invalid elapsed time")
            root[0].set("time", original_time)
        for key in ("errors", "skipped"):
            root.set(key, "1")
            replay(key)
            root.set(key, "0")
        config = data["config"]
        data["config"] = "unknown"
        replay("unknown configuration")
        data["config"] = config
        (sample / "inventory.json").write_text('{"tests":[]}', encoding="utf-8")
        replay("empty inventory")
        shutil.copyfile(directory / "inventory.json", sample / "inventory.json")
        shutil.copyfile(sample / "001.log", sample / "002.log")
        if diagnostics:
            shutil.copyfile(sample / "001.err", sample / "002.err")
        duplicate = copy.deepcopy(root.find("testcase"))
        duplicate.set("name", f"{mode.lower()}.tcp-client.002")
        root.append(duplicate)
        root.set("tests", "2")
        data.update(rounds=2, runs=data["runs"]*2)
        replay("duplicate process")
        if diagnostics:
            trace = sample / "002.log"
            raw = trace.read_bytes()
            trace.write_bytes(raw.replace(b"\r\n", b"\n") if b"\r\n" in raw else raw.replace(b"\n", b"\r\n"))
            data["runs"][1] = dict(data["runs"][0], sha256=file_digest(trace))
            replay("duplicate process with different newlines")
    return 10 if diagnostics else 5


if __name__ == "__main__":
    directory = Path(sys.argv[1])
    result = verify_evidence(directory)
    first = result["runs"][0]
    n = controls((directory / "001.log").read_text(encoding="utf-8"), first["pid"])
    invalid = archive_controls(directory)
    print(f"CR1 verified {len(result['runs'])} independent runs and rejected {n} invalid client traces "
          f"and {invalid} inconsistent archives.")
