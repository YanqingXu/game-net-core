# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Single-threaded Windows process contrasts. Never part of CR6 acceptance."""

import argparse
import json
from pathlib import Path
import subprocess
import threading
import time

from verify_gateway_online import file_digest
from verify_gateway_origins import control_actions
from verify_gateway_traces import require


def capture_inert(build, path):
    """Observe only after five minutes. No application handshake or sockets."""
    from gateway_windows_threads import Census

    binary = (build/"gateway_idle_control.exe").resolve(strict=True)
    manifest = dict(mode="inert", binary=file_digest(binary), diagnostic_only=True)
    path.mkdir(parents=True, exist_ok=False)
    with (path/"threads.jsonl").open("x", encoding="ascii") as threads, (path/"trace.log").open("x") as trace, \
            (path/"native.err").open("xb") as errors, subprocess.Popen(
            [str(binary)], cwd=binary.parent, stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL, stderr=errors) as child:
        start = time.monotonic_ns()
        manifest["pid"] = child.pid
        census = None
        try:
            for n, seconds in enumerate((315, 420, 615, 735)):
                time.sleep(max(0, seconds - (time.monotonic_ns()-start)/1e9))
                if census is None:
                    census = Census(child, threads)
                print(n, (time.monotonic_ns()-start)//1000, file=trace, flush=True)
                census.record(n)
            require(child.wait(timeout=30) == 0, "bad idle exit")
            census.finish()
        finally:
            if child.poll() is None:
                child.kill()
            if census:
                census.close()
    require(file_digest(binary) == manifest["binary"], "changed idle control")
    manifest["files"] = {n: file_digest(path/n) for n in ("threads.jsonl", "trace.log", "native.err")}
    (path/"control.json").write_text(json.dumps(manifest, indent=2), encoding="ascii")
    print("inert", child.pid, file_digest(path/"control.json"))


def capture(build, path, mode):
    from gateway_windows_threads import Census

    control_actions(mode)
    binary = (build/"gateway_origin_control.exe").resolve(strict=True)
    manifest = dict(mode=mode, binary=file_digest(binary), diagnostic_only=True)
    path.mkdir(parents=True, exist_ok=False)
    with (path/"threads.jsonl").open("x", encoding="ascii") as threads, (path/"trace.log").open("xb") as output, \
            (path/"native.err").open("xb") as errors, subprocess.Popen(
            [str(binary), mode], cwd=binary.parent, stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=errors) as child:
        manifest["pid"] = child.pid
        timer = threading.Timer(860, child.kill)
        timer.start()
        census = None
        try:
            census = Census(child, threads)
            for ticket in range(271):
                line = child.stdout.readline(257)
                output.write(line)
                require(line.startswith(f"control {mode} pid={child.pid} tick={ticket} ".encode()) and
                        len(line) <= 256 and line.endswith(b"\n"), "invalid control")
                census.record(ticket)
                output.flush()
                child.stdin.write(b"\n")
                child.stdin.flush()
            require(child.wait(timeout=5) == 0 and not child.stdout.read(1), "bad control exit")
            census.finish()
        finally:
            timer.cancel()
            if child.poll() is None:
                child.kill()
            if census:
                census.close()
    require(file_digest(binary) == manifest["binary"], "changed control")
    manifest["files"] = {n: file_digest(path/n) for n in ("threads.jsonl", "trace.log", "native.err")}
    (path/"control.json").write_text(json.dumps(manifest, indent=2), encoding="ascii")
    print(mode, child.pid, file_digest(path/"control.json"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--evidence-dir", type=Path, required=True)
    parser.add_argument("--mode", required=True)
    args = parser.parse_args()
    if args.mode == "inert":
        capture_inert(args.build_dir, args.evidence_dir)
    else:
        capture(args.build_dir, args.evidence_dir, args.mode)
