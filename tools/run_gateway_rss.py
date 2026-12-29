# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Standalone Linux CR6.3 probe. Does not feed the qualification sampler."""

import argparse
import json
import os
from pathlib import Path
import platform
import queue
import re
import subprocess
import threading
import time

from verify_gateway_online import file_digest
from verify_gateway_rss import region, TAGS
from verify_gateway_traces import require

HEADER = re.compile(r"([0-9a-f]+)-([0-9a-f]+) \S+ \S+ \S+ \d+\s*(.*)")


def snapshot(pid, library):
    # Do not emit addresses or infer physical bytes from virtual sizes.
    data = dict(stage=0, mapped=0, shadow_meta=0, coverage=0, other=0, rss=0)
    found = set()
    pending = None
    with Path("/proc", str(pid), "smaps").open(encoding="utf-8") as stream:
        for line in stream:
            match = HEADER.fullmatch(line.rstrip())
            if match:
                require(not pending, "missing RSS")
                start, end = (int(match[k], 16) for k in (1, 2))
                name = match[3]
                if re.search(r"/libtsan\.so\.", name):
                    found.add(name)
                pending = region(start, end, name, bool(library))
                if pending == "stage":
                    data["mapped"] += end-start
                if pending == "shadow_meta":
                    data["coverage"] += end-start
            elif line.startswith("Rss:"):
                _, value, unit = line.split()
                require(pending and unit == "kB" and 0 <= int(value)*1024 <= end-start, "RSS field")
                data[pending] += int(value)*1024
                data["rss"] += int(value)*1024
                pending = None
    require(not pending and found == ({str(library)} if library else set()), "runtime mismatch")
    return data


def identity(build, folder):
    config = (build/"CMakeCache.txt").read_text().splitlines()
    cache = dict(line.split("=", 1) for line in config if not line.startswith(("//", "#")) and "=" in line)
    require(platform.system() == "Linux" and platform.machine() == "x86_64" and os.sysconf("SC_PAGE_SIZE") == 4096,
            "requires x86-64 Linux with 4 KiB pages")
    require(cache["GATEWAY_RSS_PROBE:BOOL"] == cache["GATEWAY_RECOVERY_STORAGE:BOOL"] == "ON"
            and cache["GATEWAY_RECOVERY_PROBE:BOOL"] == "OFF" and cache["CMAKE_BUILD_TYPE:STRING"] == "Debug",
            "build dedicated stage diagnostic")
    require(not any(k.startswith("MALLOC_") or k in ("GLIBC_TUNABLES", "LD_PRELOAD", "TSAN_OPTIONS")
                    for k in os.environ), "external runtime options")
    source = Path(cache["CMAKE_HOME_DIRECTORY:INTERNAL"])
    files = {p.name: file_digest(p) for p in sorted(source.iterdir()) if p.is_file()}
    (folder/"sources.json").write_text(json.dumps(files, indent=2))
    tsan = "-fsanitize=thread" in (build/"build.ninja").read_text()
    if not tsan:
        return None, None
    compiler = cache["CMAKE_CXX_COMPILER:FILEPATH"]
    library = Path(subprocess.check_output([compiler, "-print-file-name=libtsan.so"], text=True).strip()).resolve()
    version = subprocess.check_output(["dpkg-query", "-W", "libtsan2"], text=True).split()[1]
    require(version.startswith("14.2.0-"), "unverified TSan layout")
    return library, dict(package=version, sha256=file_digest(library))


def collect(child, folder, library):
    messages = queue.Queue(maxsize=16)

    def read():
        try:
            with (folder/"trace.log").open("xb") as out:
                while line := child.stdout.readline(513):
                    require(len(line) <= 512 and line.endswith(b"\n"), "invalid probe trace")
                    out.write(line)
                    if line.startswith(b"cr6 sample="):
                        messages.put_nowait("t"+line.split()[1].split(b"=")[1].decode())
                    if line.startswith(b"cr63 point="):
                        messages.put_nowait(line.split(b"=")[1].strip().decode())
            messages.put_nowait(None)
        except Exception as exc:
            messages.put_nowait(exc)

    pump = threading.Thread(target=read, daemon=True)
    start = time.monotonic_ns()
    pump.start()
    seq = 0
    with (folder/"rss.jsonl").open("x") as log:
        for index, expected in enumerate(TAGS):
            dense = TAGS.index("t3") < index <= TAGS.index("held")
            while True:
                require(time.monotonic_ns()-start < 90_000_000_000 and seq < 4096, "probe timeout")
                try:
                    tag = messages.get(timeout=0.008 if dense else 30)
                    require(tag == expected, f"probe expected {expected}, got {tag}")
                except queue.Empty:
                    require(dense, "missing handshake")
                    tag = "poll"
                us = (time.monotonic_ns()-start)//1000
                data = snapshot(child.pid, library)
                end = (time.monotonic_ns()-start)//1000
                print(json.dumps(dict(data, seq=seq, tag=tag, us=us, end=end, pid=child.pid)), file=log, flush=True)
                seq += 1
                if tag != "poll":
                    child.stdin.write(b"\n")
                    child.stdin.flush()
                    break
    require(child.wait(timeout=5) == 0 and messages.get(timeout=5) is None, "bad probe exit")
    pump.join()


def run(build, folder):
    folder.mkdir(exist_ok=False, parents=True)
    binary = (build/"gateway_consumer").resolve(strict=True)
    digest = file_digest(binary)
    library, runtime = identity(build, folder)
    env = os.environ.copy()
    if library:
        env["TSAN_OPTIONS"] = "halt_on_error=1:profile_memory="+str(folder/"profile")
    with (folder/"native.err").open("xb") as err, subprocess.Popen(
            [str(binary), "--cr63-probe"], cwd=binary.parent, env=env, stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=err) as child:
        try:
            collect(child, folder, library)
        finally:
            if child.poll() is None:
                child.kill()
    if library:
        (folder/f"profile.{child.pid}").rename(folder/"runtime.log")
    else:
        (folder/"runtime.log").touch(exist_ok=False)
    require(file_digest(binary) == digest, "binary changed")
    manifest = dict(diagnostic_only=True, machine=platform.machine(), pid=child.pid, binary=digest,
                    tsan=bool(library), runtime=runtime, exit=child.returncode)
    manifest["files"] = {n: file_digest(folder/n) for n in
                         ("rss.jsonl", "sources.json", "native.err", "trace.log", "runtime.log")}
    path = folder/"probe.json"
    path.write_text(json.dumps(manifest, indent=2))
    print(file_digest(path), folder.name+"/probe.json")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", required=True, type=Path)
    parser.add_argument("--evidence-dir", required=True, type=Path)
    args = parser.parse_args()
    run(args.build_dir.resolve(), args.evidence_dir.resolve())
