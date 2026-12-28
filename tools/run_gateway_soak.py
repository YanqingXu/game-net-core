# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Capture a single continuous installed-consumer process for OL5."""

import argparse
from contextlib import contextmanager
import ctypes
import platform
from pathlib import Path

from run_gateway_resources import capture, save
from verify_gateway_resources import file_digest, policy
from verify_gateway_traces import require


def registration(system, digest, smoke, bounded=False):
    require(not bounded or system == "Windows", "Windows storage only")
    waves, ticks = (3, 2) if smoke else (102, 18)
    profile = policy(system, waves, digest)
    return dict(schema="OL5.1", system=system, binary_sha256=digest, smoke=smoke,
                **({"storage": "join-192x512-192x2048"} if bounded else {}),
                waves=waves, ticks=ticks, tick_ms=2000, residents=8, guests=32, lifetimes=34,
                warmup=2, max_gap_ms=4500, max_slots=360, max_framing=32,
                **{k: profile[k] for k in ("period_ms", "jitter_ms", "caps", "allowance",
                                           "strict_transitions", "strict_bytes",
                                           "plateau_transitions", "plateau_bytes")})


@contextmanager
def sampler_priority():
    """One priority step on the supervisor's sampling thread only."""
    if platform.system() != "Windows":
        yield
        return
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.GetCurrentThread.restype = ctypes.c_void_p
    kernel.GetThreadPriority.argtypes = [ctypes.c_void_p]
    kernel.SetThreadPriority.argtypes = [ctypes.c_void_p, ctypes.c_int]
    thread = kernel.GetCurrentThread()
    previous = kernel.GetThreadPriority(thread)
    if previous != 0:
        require(previous != 0x7fffffff, "cannot read sampler priority")
        yield
        return
    if not kernel.SetThreadPriority(thread, 1):  # THREAD_PRIORITY_ABOVE_NORMAL
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        yield
    finally:
        if not kernel.SetThreadPriority(thread, previous):
            raise ctypes.WinError(ctypes.get_last_error())


def run(build, directory, smoke):
    system = platform.system()
    binary = (build/("gateway_consumer.exe" if system == "Windows" else "gateway_consumer")).resolve(strict=True)
    cache = (build/"CMakeCache.txt").read_text(encoding="utf-8", errors="replace").splitlines()
    require("GATEWAY_ALLOCATION_PROBE:BOOL=OFF" in cache and
            "GATEWAY_PAGE_PROBE:BOOL=OFF" in cache, "instrumented binary")
    require(smoke or "CMAKE_BUILD_TYPE:STRING=Release" in cache, "Release required")
    directory.mkdir(exist_ok=False, parents=True)
    profile = registration(system, file_digest(binary), smoke, "GATEWAY_SOAK_STORAGE:BOOL=ON" in cache)
    contract = directory/"policy.json"
    save(contract, profile)
    with sampler_priority():
        result = capture(binary, directory/"measured", profile["waves"], profile, contract, soak=True)
    print(result)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--evidence-dir", type=Path, required=True)
    parser.add_argument("--smoke", action="store_true")
    args = parser.parse_args()
    run(args.build_dir, args.evidence_dir, args.smoke)
