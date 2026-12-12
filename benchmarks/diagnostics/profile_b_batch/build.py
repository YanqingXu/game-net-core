#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0
"""Build isolated variants using the Release benchmark's exact Ninja inputs."""
import hashlib
import json
from pathlib import Path
import shlex
import shutil
import subprocess
import sys

here = Path(__file__).resolve().parent
repo, build, dest = (Path(arg).resolve() for arg in sys.argv[1:])
dest.mkdir()
source = repo / "examples/runtime_profiles/MultiIoQueuedEvent.cc"
target = "gamenet_multi_io_queued_benchmark"
contract = "gnt_contract_runtime_model_e81f64a8fb"

def run(*args):
    subprocess.run(args, cwd=build, check=True)

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def commands(name):
    lines = subprocess.check_output(["ninja", "-t", "commands", name], cwd=build, text=True)
    return [shlex.split(line) for line in lines.splitlines()]

def link_line(name):
    line = commands(name)[-1]
    if line[:2] != [":", "&&"] or line[-2:] != ["&&", ":"]:
        raise ValueError("expected a Ninja CMake link command")
    return line[2:-2]

original = build / "benchmarks" / target
cc, = [c for c in commands(target) if "-c" in c and c[-1] == str(source)]
if "-O3" not in cc or "-DNDEBUG" not in cc or "-std=c++23" not in cc:
    raise ValueError("expected a C++23 Release build")
compiler = cc[0]
flags = cc[:cc.index("-MD")]
candidate = dest / source.name
obj = dest / "owner.o"
# Never patch the working tree. Reject a mismatched source before using the diff.
text = source.read_bytes().replace(b"\r\n", b"\n")
if hashlib.sha1(b"blob %d\0" % len(text) + text).hexdigest() != "6a0d299a7254698fe2cbe6d5033204d69c15a778":
    raise ValueError("Profile B source drift")
candidate.write_bytes(text)
run("patch", "--batch", "--fuzz=0", str(candidate), str(here / "owner.patch"))
run(compiler, "-std=c++23", "-O2", "-Wall", "-Wextra", "-Werror", here / "test_batch.cpp",
    "-o", dest / "test-batch")
run(dest / "test-batch")
run(*flags, "-I", here, "-c", candidate, "-o", obj)

def link(name, path, batch, probe=None, trace=False):
    args = link_line(name)
    args[args.index("-o") + 1] = path
    # Resolve the candidate before the original archive member can be pulled in.
    index = args.index("examples/libgamenet_runtime_profile_demo_support.a")
    if batch:
        args.insert(index, obj)
    if probe:
        args.insert(index, probe)
        args.append("-Wl,--wrap=accept4")
        if trace:
            args.extend(["-Wl,--wrap=send", "-Wl,--wrap=read"])
    run(*args)

link(contract, dest / "test-profile", True)
for _ in range(10):
    subprocess.run([dest / "test-profile"], check=True, timeout=30)
print("Bounded batch and 10 Profile B contract runs passed", flush=True)
for phase in ("timing", "trace"):
    trace = phase == "trace"
    for nodelay in (False, True):
        probe = None
        if nodelay or trace:
            probe = dest / f"probe-{phase}-{int(nodelay)}.o"
            run(compiler, "-std=c++23", "-O3", "-DNDEBUG", "-Wall", "-Wextra", "-Werror",
                f"-DTRACE={int(trace)}", f"-DNODELAY={int(nodelay)}", "-c", here / "probe.cpp", "-o", probe)
        for batch in (False, True):
            arm = ("default", "server", "batch", "both")[int(nodelay) + 2 * int(batch)]
            path = dest / f"{phase}-{arm}"
            if not batch and not probe:
                shutil.copy2(original, path)
            else:
                link(target, path, batch, probe, trace)
paths = [source, candidate, obj, original, repo / "benchmarks/runtime_profiles/multi_io_queued.cpp"]
paths.extend(build / arg for arg in link_line(target) if arg.endswith((".a", ".o")))
paths.extend(p for p in here.iterdir() if p.is_file())
info = {"compiler": subprocess.check_output([compiler, "--version"], text=True).splitlines()[0],
        "original": digest(original), "variant_source": digest(candidate),
        "inputs": {str(p.relative_to(repo) if p.is_relative_to(repo) else p): digest(p) for p in paths}}
(dest / "build.json").write_text(json.dumps(info, indent=2) + "\n")
