# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Observe the OL4 consumer from its supervisor, never from an event loop."""

from __future__ import annotations

from contextlib import nullcontext
import ctypes
import json
import os
import platform
from pathlib import Path
import queue
import subprocess
import threading
import time

from verify_gateway_online import file_digest
from verify_gateway_resources import policy, replay, registration, summary
from verify_gateway_traces import require


def affinity_mask(kernel, handle):
    mask, system = ctypes.c_size_t(), ctypes.c_size_t()
    if not kernel.GetProcessAffinityMask(ctypes.c_void_p(handle), ctypes.byref(mask), ctypes.byref(system)):
        raise ctypes.WinError(ctypes.get_last_error())
    return mask.value


class Windows:
    """Read-only query of our child. No handles are opened in the measured process."""

    def __init__(self, pid: int):
        from ctypes import wintypes as w

        class Memory(ctypes.Structure):
            _fields_ = [("cb", w.DWORD), ("faults", w.DWORD)] + [(key, ctypes.c_size_t) for key in (
                "peak", "working", "peak_paged", "paged", "peak_nonpaged", "nonpaged",
                "pagefile", "peak_pagefile", "private")]

        class ProcessEntry(ctypes.Structure):
            _fields_ = [("size", w.DWORD), ("usage", w.DWORD), ("pid", w.DWORD),
                        ("heap", ctypes.c_size_t), ("module", w.DWORD), ("threads", w.DWORD),
                        ("parent", w.DWORD), ("priority", w.LONG), ("flags", w.DWORD),
                        ("exe", w.WCHAR*260)]

        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        psapi = ctypes.WinDLL("psapi", use_last_error=True)
        kernel.OpenProcess.argtypes = [w.DWORD, w.BOOL, w.DWORD]
        kernel.OpenProcess.restype = w.HANDLE
        kernel.CloseHandle.argtypes = [w.HANDLE]
        kernel.GetProcessHandleCount.argtypes = [w.HANDLE, ctypes.POINTER(w.DWORD)]
        kernel.CreateToolhelp32Snapshot.argtypes = [w.DWORD, w.DWORD]
        kernel.CreateToolhelp32Snapshot.restype = w.HANDLE
        kernel.Process32FirstW.argtypes = kernel.Process32NextW.argtypes = [w.HANDLE, ctypes.POINTER(ProcessEntry)]
        psapi.GetProcessMemoryInfo.argtypes = [w.HANDLE, ctypes.POINTER(Memory), w.DWORD]
        self.memory = Memory()
        self.memory.cb = ctypes.sizeof(Memory)
        self.count, self.entry = w.DWORD(), ProcessEntry()
        self.pid, self.kernel, self.psapi = pid, kernel, psapi
        self.handle = kernel.OpenProcess(0x0410, False, pid)
        if not self.handle:
            raise ctypes.WinError(ctypes.get_last_error())

    def threads(self) -> int:
        # PROCESSENTRY32W already supplies cntThreads. Stop at the child
        # instead of iterating every thread on the host for every sample.
        snapshot = self.kernel.CreateToolhelp32Snapshot(0x2, 0)
        if snapshot == ctypes.c_void_p(-1).value:
            raise ctypes.WinError(ctypes.get_last_error())
        try:
            self.entry.size = ctypes.sizeof(self.entry)
            valid = self.kernel.Process32FirstW(snapshot, ctypes.byref(self.entry))
            while valid:
                if self.entry.pid == self.pid:
                    return self.entry.threads
                valid = self.kernel.Process32NextW(snapshot, ctypes.byref(self.entry))
            raise ctypes.WinError(ctypes.get_last_error())
        finally:
            self.kernel.CloseHandle(snapshot)

    def read(self) -> dict:
        if not self.psapi.GetProcessMemoryInfo(self.handle, ctypes.byref(self.memory), self.memory.cb):
            raise ctypes.WinError(ctypes.get_last_error())
        if not self.kernel.GetProcessHandleCount(self.handle, ctypes.byref(self.count)):
            raise ctypes.WinError(ctypes.get_last_error())
        return dict(handles=self.count.value, threads=self.threads(), private=self.memory.private,
                    working_set=self.memory.working)

    def close(self) -> None:
        self.kernel.CloseHandle(self.handle)


class Linux:
    def __init__(self, pid: int):
        self.root = Path("/proc", str(pid))

    def read(self) -> dict:
        # Reading the child's directory opens a descriptor in the supervisor.
        with os.scandir(self.root / "fd") as entries:
            fds = sum(1 for _ in entries)
        with os.scandir(self.root / "task") as entries:
            threads = sum(1 for _ in entries)
        with (self.root / "smaps_rollup").open(encoding="ascii") as memory:
            for line in memory:
                if line.startswith("Rss:"):
                    _, size, unit = line.split()
                    require(unit == "kB", "invalid Linux Rss unit")
                    return dict(fds=fds, threads=threads, rss=int(size)*1024)
        raise OSError("missing process RSS")

    def close(self) -> None:
        pass


def save(path: Path, data: dict) -> None:
    with path.open("x", encoding="utf-8") as out:
        json.dump(data, out, indent=2, allow_nan=False)


def capture(binary: Path, folder: Path, rounds: int, profile: dict, contract: Path,
            *, probe: str | None = None, soak: bool = False, recovery: bool = False, thread_log=None) -> dict:
    require(thread_log is None or (recovery and profile["system"] == "Windows"), "thread census scope")
    require(probe in (None, "original", "batched"), "unknown allocation probe")
    folder.mkdir()
    digest = file_digest(contract)
    require(file_digest(binary) == profile["binary_sha256"], "changed consumer before launch")
    trace, series = folder / "pressure.log", folder / "samples.jsonl"
    messages = queue.Queue(maxsize=4)
    started = time.monotonic_ns()
    deadline = started + (45+30*rounds)*1_000_000_000
    mode = "--probe-" + probe if probe else "--resources"
    last = 10*rounds+1
    if soak:
        require(not probe and rounds in (3, 102), "invalid OL5 mode")
        mode = "--soak"
        last = (profile["ticks"]+1)*rounds+1
        deadline = started + (60 + rounds*(2*profile["ticks"]+2))*1_000_000_000
    diagnostics = (folder/"allocations.log").open("xb") if probe else nullcontext(subprocess.STDOUT)
    if recovery:
        require(not probe and not soak and rounds in (1, 62), "invalid CR6 mode")
        mode = "--cr6"
        last = profile["ticks"] * rounds + 1
        deadline = started + profile["timeout_s"] * 1_000_000_000
        diagnostics = (folder/"native.err").open("xb")
    batched = soak or recovery
    environment = None
    if recovery and "linux_mmap_threshold" in profile:
        require(platform.system() == "Linux" and profile["linux_mmap_threshold"] == 131072,
                "unexpected CR6 allocation profile")
        environment = {**os.environ, "MALLOC_MMAP_THRESHOLD_": "131072"}
    with diagnostics as errors, subprocess.Popen(
            [str(binary), mode, str(rounds)], cwd=binary.parent,
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=errors, env=environment) as child:
        # In an OL5 run a blocked filesystem must not delay notification
        # of a sample already emitted by the child. Only immutable batches
        # cross this queue. Reject saturation rather than dropping records.
        batches = queue.Queue(maxsize=32)

        def write_batches() -> None:
            try:
                with trace.open("xb") as stream:
                    while (block := batches.get()) is not None:
                        stream.write(block)
                        stream.flush()
                messages.put_nowait(None)
            except Exception as exc:
                messages.put_nowait(exc)

        def read_soak() -> None:
            block = bytearray()
            try:
                while row := child.stdout.readline(513):
                    require(len(row) <= 512 and row.endswith(b"\n"), "invalid child output")
                    block.extend(row)
                    boundary = row.startswith(b"cr6 sample=" if recovery else b"ol4 ")
                    if boundary:
                        messages.put_nowait(int(row.split()[1].split(b"=")[1]))
                    if boundary or len(block) >= 65536:
                        batches.put_nowait(bytes(block))
                        block.clear()
                if block:
                    batches.put_nowait(bytes(block))
                batches.put_nowait(None)
            except Exception as exc:
                messages.put_nowait(exc)

        def pump() -> None:
            try:
                with trace.open("xb") as stream:
                    while row := child.stdout.readline(513):
                        require(len(row) <= 512 and row.endswith(b"\n"), "invalid child output")
                        stream.write(row)
                        if row.startswith(b"ol4 "):
                            stream.flush()
                            messages.put_nowait(int(row.split()[1].split(b"=")[1]))
                messages.put_nowait(None)
            except Exception as exc:
                messages.put_nowait(exc)

        if batched:
            writer = threading.Thread(target=write_batches, daemon=True)
            writer.start()
        reader = threading.Thread(target=read_soak if batched else pump, daemon=True)
        reader.start()
        observer = None
        census = None
        try:
            observer = Windows(child.pid) if profile["system"] == "Windows" else Linux(child.pid)
            if thread_log is not None:
                from gateway_windows_threads import Census
                census = Census(child, thread_log)
            with series.open("x", encoding="ascii") as log:
                seq = 0
                period = profile["period_ms"] * 1_000_000
                due = deadline
                progress = started
                deferred = None
                while True:
                    now = time.monotonic_ns()
                    require(now < deadline, "resource consumer timeout")
                    if recovery:
                        require(now-progress <= (profile["max_gap_ms"]+profile["clock_skew_ms"])*1_000_000,
                                "CR6 checkpoint timeout")
                    if now >= due:
                        ticket = -1
                    elif deferred is not None:
                        ticket, deferred = deferred, None
                    else:
                        until = min(deadline, due)
                        if recovery:
                            until = min(until, progress + (profile["max_gap_ms"]+profile["clock_skew_ms"])*1_000_000)
                        try:
                            ticket = messages.get(timeout=(until-now)/1e9)
                        except queue.Empty:
                            continue
                    if isinstance(ticket, Exception):
                        raise ticket
                    if ticket is None:
                        break
                    timestamp = time.monotonic_ns()
                    # A notification may win the wait just as a periodic
                    # sample becomes due. Preserve both, including at drain.
                    if ticket != -1 and timestamp >= due:
                        deferred, ticket = ticket, -1
                    values = observer.read()
                    sample = dict(seq=seq, pid=child.pid, ticket=ticket, us=(timestamp-started)//1000, values=values)
                    if recovery and "windows_affinity" in profile:
                        sample["affinity"] = affinity_mask(observer.kernel, observer.handle)
                        require(sample["affinity"] == profile["windows_affinity"], "child CPU mask changed")
                    log.write(json.dumps(sample) + "\n")
                    seq += 1
                    if ticket == -1:
                        due += period
                    else:
                        progress = timestamp
                        if census:
                            census.record(ticket)
                        if ticket == 0:
                            due = timestamp + period
                        if ticket == last:
                            due = deadline
                        log.flush()
                        child.stdin.write(b"\n")
                        child.stdin.flush()
            require(child.wait(timeout=5) == 0, "consumer failed, see pressure.log")
            if census:
                census.finish()
            reader.join(timeout=5)
            require(not reader.is_alive(), "unfinished trace writer")
            if batched:
                writer.join(timeout=5)
                require(not writer.is_alive(), "unfinished batch writer")
        except BaseException:
            child.kill()
            if batched:
                try:
                    batches.put_nowait(None)
                except queue.Full:
                    pass
            raise
        finally:
            if observer:
                observer.close()
            if census:
                census.close()
    finished = time.monotonic_ns()
    require(file_digest(binary) == profile["binary_sha256"] and file_digest(contract) == digest,
            "binary or registration changed during capture")
    save(folder/"run.json", dict(pid=child.pid, begin_ns=started, end_ns=finished, rounds=rounds,
                                 contract_sha256=digest, binary_sha256=profile["binary_sha256"],
                                 trace_sha256=file_digest(trace), samples_sha256=file_digest(series),
                                 **({"stderr_sha256": file_digest(folder/"native.err")} if recovery else {})))
    if batched:
        return dict(pid=child.pid, samples=seq)
    return replay(folder, profile, contract, rounds)


def run_resources(binary: Path, directory: Path, windows: int, digest: str) -> dict:
    profile = policy(platform.system(), windows, digest)
    rules = directory / "policy.json"
    save(rules, profile)
    calibration = capture(binary, directory/"calibration", profile["warmup"], profile, rules)
    frozen = registration(profile, calibration, file_digest(rules))
    contract = directory / "baseline.json"
    save(contract, frozen)
    print("OL4 calibration frozen", frozen["baseline"], flush=True)
    measured = capture(binary, directory/"measured", profile["warmup"] + windows, profile, contract)
    return summary(profile, frozen, measured, file_digest(contract))
