# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Register and capture the single-process CR6 workload before offline replay."""

import argparse
from contextlib import contextmanager, nullcontext
import ctypes
import json
import os
from pathlib import Path
import platform
import subprocess
import xml.etree.ElementTree as ET

from run_gateway_resources import affinity_mask, capture, save
from run_gateway_soak import sampler_priority
from verify_gateway_client import consumer_binary
from verify_gateway_resources import file_digest, policy
from verify_gateway_traces import require

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT/"tests/cmake/gateway_install_consumer"


def registration(system: str, digest: str, smoke: bool, config: str, sources: str, inventory: str,
                 linux_mmap: bool = False, windows_pair: bool = False, manifest: str | None = None,
                 storage: bool = False) -> dict:
    require(config == "Release" or (smoke and config == "Debug"), "formal capture requires Release")
    require(not linux_mmap or (system == "Linux" and config == "Release"), "Linux Release only")
    require(not windows_pair or (system == "Windows" and config == "Release"), "Windows Release only")
    require(manifest is None or (system == "Windows" and config == "Release" and not windows_pair),
            "the application manifest requires a separate Windows Release run")
    require(not storage or not (linux_mmap or windows_pair or manifest), "mixed recovery allocation policies")
    base = policy(system, 62, digest)
    return dict(schema="CR6", smoke=smoke, system=system, config=config, binary_sha256=digest,
                source_sha256=sources, inventory_sha256=inventory, windows=1 if smoke else 62,
                warmup=0 if smoke else 2, ticks=6 if smoke else 20, measured_s=0 if smoke else 3600,
                timeout_s=90 if smoke else 4080, max_gap_ms=30000, clock_skew_ms=250,
                window_ms=0 if smoke else 60000, max_window_ms=65000, block_windows=10,
                cases=[1, 2, 3, 4, 5], peers=47, commands=78, max_rows=3072,
                **({"linux_mmap_threshold": 131072} if linux_mmap else {}),
                **({"windows_affinity": 5} if windows_pair else {}),
                **({"windows_manifest_sha256": manifest} if manifest else {}),
                **({"stage_storage": 64 << 20, "max_mappings": 128} if storage else {}),
                **{k: base[k] for k in ("period_ms", "jitter_ms", "caps", "allowance", "strict_transitions",
                                         "strict_bytes", "plateau_transitions", "plateau_bytes")})


def candidate(source: Path) -> dict:
    files = [ROOT/"CMakeLists.txt"]
    for folder in (ROOT/"include", ROOT/"src", ROOT/"cmake", SOURCE):
        files.extend(p for p in folder.rglob("*") if p.is_file())
    snapshot = {p.relative_to(ROOT).as_posix(): file_digest(p) for p in sorted(files)}
    for p in SOURCE.iterdir():
        if p.is_file():
            require(file_digest(source/p.name) == file_digest(p), f"stale consumer source {p.name}")
    return snapshot


def short_suite(build: Path, directory: Path) -> None:
    """Keep the original build available for the independent hour run."""
    from run_gateway_consumer import run_clients
    import sys

    cache = configuration(build)
    require(cache["CMAKE_BUILD_TYPE"] == "Release", "short suite requires Release")
    snapshot = candidate(Path(cache["CMAKE_HOME_DIRECTORY"]))
    directory.mkdir(exist_ok=False, parents=True)
    subprocess.run([sys.executable, str(ROOT/"tools/run_gateway_endurance.py"), "--build-dir", str(build),
                    "--evidence-dir", str(directory/"gw50"), "--rounds", "50"], check=True)
    for stage, name in enumerate(("client", "recovery", "sessions", "burst", "restart"), 1):
        run_clients(build, "Release", directory/"short"/name, 50, f"CR{stage}")
    require(candidate(Path(cache["CMAKE_HOME_DIRECTORY"])) == snapshot, "source changed during short suite")


@contextmanager
def processor_pair(mask):
    if mask is None:
        yield
        return
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.GetCurrentProcess.restype = ctypes.c_void_p
    kernel.SetProcessAffinityMask.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
    handle = kernel.GetCurrentProcess()
    previous = affinity_mask(kernel, handle)
    require(previous & mask == mask, "requested processors unavailable")
    if not kernel.SetProcessAffinityMask(handle, mask):
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        yield
    finally:
        if not kernel.SetProcessAffinityMask(handle, previous):
            raise ctypes.WinError(ctypes.get_last_error())


def manifest_digest(path: Path) -> str:
    node = "{http://schemas.microsoft.com/SMI/2020/WindowsSettings}heapType"
    entries = ET.parse(path).getroot().findall(f".//{node}")
    require(len(entries) == 1 and entries[0].text == "SegmentHeap", "wrong Windows application manifest")
    return file_digest(path)


def configuration(build: Path, *, diagnostic=False) -> dict:
    cache = {}
    for line in (build/"CMakeCache.txt").read_text(encoding="utf-8", errors="replace").splitlines():
        if not line.startswith(("//", "#")) and "=" in line:
            key, value = line.split("=", 1)
            cache[key.split(":")[0]] = value
    require(cache.get("GATEWAY_RECOVERY_PROBE") == ("ON" if diagnostic else "OFF"), "wrong probe mode")
    require(cache.get("GATEWAY_RSS_PROBE", "OFF") == "OFF", "RSS diagnostic cannot qualify")
    if diagnostic:
        require(not cache.get("CMAKE_PROJECT_GameNetGatewayConsumer_INCLUDE"), "diagnostic with application manifest")
    require(cache.get("GATEWAY_RECOVERY_STORAGE") in ("OFF", "ON"), "missing recovery policy")
    require(all(cache.get("GATEWAY_"+key) == "OFF" for key in
                ("ALLOCATION_PROBE", "PAGE_PROBE", "PAGE_PROBE_SHORT", "SOAK_STORAGE")), "instrumented consumer")
    require((Path(cache["GameNetCore_DIR"])/"GameNetCoreConfig.cmake").is_file(), "missing installed package")
    if platform.system() == "Linux":
        require(not any(key.startswith("MALLOC_") or key in ("GLIBC_TUNABLES", "LD_PRELOAD")
                        for key in os.environ), "unset allocator environment overrides")
    return cache


def run(build: Path, directory: Path, smoke: bool, linux_mmap: bool = False, windows_pair: bool = False,
        windows_segment: bool = False, windows_lifetimes: bool = False):
    cache = configuration(build)
    require(not windows_lifetimes or (platform.system() == "Windows" and
            cache["GATEWAY_RECOVERY_STORAGE"] == "ON"), "Windows stage storage required")
    directory.mkdir(exist_ok=False, parents=True)
    config = cache["CMAKE_BUILD_TYPE"]
    inventory = directory/"inventory.json"
    inventory.write_bytes(subprocess.check_output(["ctest", "--test-dir", str(build), "-C", config, "--show-only=json-v1"]))
    binary = Path(consumer_binary(inventory)).resolve(strict=True)
    require(binary.is_relative_to(build.resolve()), "wrong build")
    source = Path(cache["CMAKE_HOME_DIRECTORY"])
    require(bool(cache.get("CMAKE_PROJECT_GameNetGatewayConsumer_INCLUDE")) == windows_segment,
            "application manifest build and requested profile differ")
    manifest = None
    if windows_segment:
        path = directory/"application.xml"
        subprocess.run(["mt.exe", "-nologo", f"-inputresource:{binary};#1", f"-out:{path}"], check=True)
        manifest = manifest_digest(path)
    snapshot = candidate(source)
    inputs = directory/"sources.json"
    inputs.write_bytes(json.dumps(snapshot, sort_keys=True, indent=2).encode())
    profile = registration(platform.system(), file_digest(binary), smoke, config, file_digest(inputs),
                           file_digest(inventory), linux_mmap, windows_pair, manifest,
                           cache["GATEWAY_RECOVERY_STORAGE"] == "ON")
    rules = directory/"policy.json"
    save(rules, profile)
    print("CR6 registered", profile, flush=True)
    census = (directory/"threads.jsonl").open("x", encoding="ascii") if windows_lifetimes else nullcontext()
    with census as log, processor_pair(profile.get("windows_affinity")), sampler_priority():
        result = capture(binary, directory/"measured", profile["windows"], profile, rules, recovery=True,
                         thread_log=log)
    require(candidate(source) == snapshot and file_digest(inputs) == profile["source_sha256"] and
            file_digest(inventory) == profile["inventory_sha256"], "candidate changed during capture")
    print("CR6 captured", result, flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--evidence-dir", type=Path, required=True)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--smoke", action="store_true")
    mode.add_argument("--short-suite", action="store_true", help="50 independent GW and CR1-5 rounds")
    parser.add_argument("--linux-mmap", action="store_true", help="pin the Linux child mmap threshold to 128 KiB")
    parser.add_argument("--windows-pair", action="store_true", help="use Windows logical processors 0 and 2")
    parser.add_argument("--windows-segment", action="store_true", help="verify and register the Segment Heap manifest")
    parser.add_argument("--windows-lifetimes", action="store_true", help="also observe child thread entries and lifetimes")
    args = parser.parse_args()
    if args.short_suite:
        if args.linux_mmap or args.windows_pair or args.windows_segment or args.windows_lifetimes:
            parser.error("process controls are scoped to the mixed workload")
        short_suite(args.build_dir, args.evidence_dir)
    else:
        run(args.build_dir, args.evidence_dir, args.smoke, args.linux_mmap, args.windows_pair, args.windows_segment,
            args.windows_lifetimes)
