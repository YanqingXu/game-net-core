#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0
"""Use the existing diagnostic's build-directory copy, without touching Core."""
from hashlib import sha256
from pathlib import Path
import json
import shlex
import subprocess
import sys

here = Path(__file__).resolve().parent
pinned = sys.argv[-1] == "--affinity"
cache_study = pinned or sys.argv[-1] == "--cache"
build, previous, dest = (Path(arg).resolve() for arg in sys.argv[1:4])
dest.mkdir()
target = "gamenet_multi_io_queued_benchmark"
contract = "gnt_contract_runtime_model_e81f64a8fb"


def run(*args):
    subprocess.run(args, check=True, cwd=build, timeout=120)


def commands(name):
    lines = subprocess.check_output(["ninja", "-t", "commands", name], text=True, cwd=build)
    return [shlex.split(s) for s in lines.splitlines()]


def compile_line(filename):
    cc, = [c for c in commands(target) if "-c" in c and c[-1].endswith("/" + filename)]
    if not {"-std=c++23", "-DNDEBUG", "-O3"}.issubset(cc):
        raise ValueError(cc)
    return cc[:cc.index("-MD")]


def link(name, output, owner, probe=None):
    line = commands(name)[-1]
    if line[:2] != [":", "&&"] or line[-2:] != ["&&", ":"]:
        raise ValueError(line)
    args = line[2:-2]
    args[args.index("-o") + 1] = dest / output
    at = args.index("examples/libgamenet_runtime_profile_demo_support.a")
    if owner:
        args.insert(at, owner)
    if probe:
        obj, = [o for o in args if str(o).endswith("/multi_io_queued.cpp.o")]
        args[args.index(obj)] = dest / "paced.o"
        args.insert(at, probe)
        args.extend(["-Wl,--wrap=accept4", "-Wl,--wrap=send"])
    run(*args)


def digest(p):
    return sha256(p.read_bytes()).hexdigest()


def replace_owner(source, result):
    text = source.read_text()
    if text.count('#include "OwnerBatch.h"') != 1 or text.count("study::OwnerBatch") != 1:
        raise ValueError(source)
    result.write_text(text.replace('#include "OwnerBatch.h"', '#include "OnDemandBatch.h"')
                      .replace("study::OwnerBatch", "study::OnDemandBatch")
                      .replace("using study::OnDemandBatch;", "using OwnerBatch = study::OnDemandBatch;"))


owner_flags = compile_line("MultiIoQueuedEvent.cc")
client_flags = compile_line("multi_io_queued.cpp")
cxx = owner_flags[0]
unit = [cxx, "-std=c++23", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread", "-I", here]
run(*unit, "-DSTUDY_TEST_FAILURE", here / "test_storage.cpp", "-o", dest / "test-storage")
stats = subprocess.check_output([dest / "test-storage"], timeout=20)
(dest / "storage.json").write_bytes(stats)
print(stats.decode().strip(), flush=True)
replace_owner(here.parent / "test_batch.cpp", dest / "test_tail.cpp")
run(*unit, dest / "test_tail.cpp", "-o", dest / "test-tail")
run(dest / "test-tail")
fixed = previous / "MultiIoQueuedEvent.cc"
if digest(fixed) != "435e565a9d0f177c3be20b78ee9cac008ad54fc6f6e583b15a5a0fe18df42d98":
    raise ValueError("fixed candidate drift")
candidate = dest / "on_demand.cc"
replace_owner(fixed, candidate)
if pinned:
    client_flags.append("-DSTUDY_PINNED")
    # Keep the contract binary unpinned. Only the timed copy needs worker
    # placement and a one-time record of which owner accepted each peer.
    source = candidate.read_text()
    for anchor, line in (
        ("    server_.setThreadNum(callbackState_->options.ioThreads);",
         "    server_.setThreadInitCallback([](auto*) { placement::worker(); });"),
        ("            if (connection->connected()) {",
         "                placement::connected(connection->peerAddress().port());"),
    ):
        if source.count(anchor) != 1:
            raise ValueError(anchor)
        source = source.replace(anchor, anchor + "\n" + line)
    timed = dest / "pinned.cc"
    timed.write_text('#include "Affinity.h"\n' + source)
run(*client_flags, "-c", here / "paced.cpp", "-o", dest / "paced.o")
variants = {"server": (0, 0), "fixed": (0, 0), "lazy": (64, 0), "tight": (1, 0)}
if cache_study:
    variants = {"fixed": (0, 0), "lazy": (64, 0), "cache1": (64, 1), "cache2": (64, 2)}
    cache_tests = []
    for depth in (1, 2):
        flag = f"-DSTUDY_CACHE_SLOTS={depth}"
        run(*unit, flag, dest / "test_tail.cpp", "-o", dest / "test-cache-tail")
        run(dest / "test-cache-tail")
        for limit in (1, 64):
            run(*unit, flag, f"-DSTUDY_BLOCKS={limit}", "-DSTUDY_TEST_FAILURE",
                here / "test_cache.cpp", "-o", dest / "test-cache")
            result = subprocess.check_output([dest / "test-cache"], timeout=20)
            if limit == 64:
                cache_tests.append(json.loads(result))
    (dest / "cache.json").write_text(json.dumps(cache_tests, indent=2) + "\n")
if pinned:
    variants = {"lazy": (64, 0), "cache1": (64, 1)}
for name, (slots, depth) in variants.items():
    options = [f"-DSTUDY_BLOCKS={slots}", f"-DSTUDY_CACHE_SLOTS={depth}"]
    probe = dest / f"{name}-probe.o"
    run(*unit, *options, "-c", here / "socket_probe.cpp", "-o", probe)
    obj = None
    if name == "fixed":
        obj = previous / "owner.o"
    if slots:
        obj = dest / f"{name}.o"
        run(*owner_flags, *options, "-I", here, "-c", candidate, "-o", obj)
        test = "test-" + name
        link(contract, test, obj)
        for _ in range(10):
            subprocess.run([dest / test], check=True, timeout=30)
        print(name, "10 Profile B contracts passed", flush=True)
        if pinned:
            obj = dest / f"{name}-pinned.o"
            run(*owner_flags, *options, "-I", here, "-c", timed, "-o", obj)
    link(target, name, obj, probe)
meta = json.loads((previous / "build.json").read_text())
meta["on_demand_source"] = digest(candidate)
if pinned:
    meta["pinned_source"] = digest(timed)
meta["paced_sources"] = {p.name: digest(p) for p in here.iterdir() if p.is_file()}
meta["binaries"] = {n: digest(dest/n) for n in variants}
(dest / "build.json").write_text(json.dumps(meta, indent=2) + "\n")
