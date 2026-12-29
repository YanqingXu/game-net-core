# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Read thread metadata for the supervisor's own gateway child only (Windows x64)."""

import ctypes as c
from ctypes import wintypes as w
import json
import os
from pathlib import Path
import subprocess
import threading

from verify_gateway_origins import classify, lifetime
from verify_gateway_traces import require

P = c.c_void_p
D = w.DWORD
F = w.FILETIME
kernel = c.WinDLL("kernel32", use_last_error=True)
psapi = c.WinDLL("psapi", use_last_error=True)


class Thread(c.Structure):
    # PSS_THREAD_ENTRY, PSS_CAPTURE_THREADS only. No thread context or VA clone.
    _fields_ = [
        ("status", D), ("teb", P), ("pid", D), ("tid", D), ("affinity", P),
        ("priority", c.c_int), ("base_priority", c.c_int), ("call", P), ("number", w.WORD),
        ("created", F), ("exit", F), ("kernel", F), ("user", F), ("entry", P),
        ("stamp", F), ("flags", D), ("suspend", w.WORD), ("length", w.WORD), ("context", P)]


class Region(c.Structure):
    _fields_ = [("start", P), ("base", P), ("protection", D), ("partition", w.WORD),
                ("size", c.c_size_t), ("state", D), ("protect", D), ("kind", D)]


def bind(fn, result, *args):
    fn.restype, fn.argtypes = result, args
    return fn


capture = bind(kernel.PssCaptureSnapshot, D, P, D, D, c.POINTER(P))
create = bind(kernel.PssWalkMarkerCreate, D, P, c.POINTER(P))
walk = bind(kernel.PssWalkSnapshot, D, P, D, P, P, D)
dispose = bind(kernel.PssWalkMarkerFree, D, P)
release = bind(kernel.PssFreeSnapshot, D, P, P)
current = bind(kernel.GetCurrentProcess, P)()
query = bind(kernel.VirtualQueryEx, c.c_size_t, P, P, c.POINTER(Region), c.c_size_t)
image = bind(psapi.GetMappedFileNameW, D, P, P, w.LPWSTR, D)
open_thread = bind(kernel.OpenThread, P, D, w.BOOL, D)
pid_of = bind(kernel.GetProcessIdOfThread, D, P)
times = bind(kernel.GetThreadTimes, w.BOOL, P, P, P, P, P)
process_times = bind(kernel.GetProcessTimes, w.BOOL, P, P, P, P, P)
close = bind(kernel.CloseHandle, w.BOOL, P)
clock = bind(kernel.GetSystemTimePreciseAsFileTime, None, c.POINTER(F))


def checked(code):
    if code:
        raise c.WinError(code)


def required(value):
    if not value:
        raise c.WinError(c.get_last_error())
    return value


def ticks(value):
    return (value.dwHighDateTime << 32) + value.dwLowDateTime


def timestamp():
    f = F()
    clock(c.byref(f))
    return ticks(f)


def dates(handle, fn=times):
    start, end, cpu, user = F(), F(), F(), F()
    required(fn(handle, c.byref(start), c.byref(end), c.byref(cpu), c.byref(user)))
    return ticks(start), ticks(end)


def snapshot(handle, pid):
    require(c.sizeof(P) == 8, "requires Windows x64")
    snap, marker = P(), P()
    result = {}
    checked(capture(handle, 0x80, 0, c.byref(snap)))
    try:
        checked(create(None, c.byref(marker)))
        try:
            while True:
                row = Thread()
                code = walk(snap, 3, marker, c.byref(row), c.sizeof(row))
                if code == 259:  # ERROR_NO_MORE_ITEMS
                    break
                checked(code)
                require(row.pid == pid and row.tid not in result, "snapshot identity")
                if not row.flags & 1:
                    result[row.tid] = (ticks(row.created), row.entry)
        finally:
            checked(dispose(marker))
    finally:
        checked(release(current, snap))
    return result


class Entries:
    def __init__(self):
        self.known = {}
        self.modules = {}

    def token(self, handle, address):
        # Compare the full mapped image path and exact image-relative entry,
        # not the ASLR base, basename or wait reason. Only ordinals escape.
        if not address:
            return None
        region = Region()
        required(query(handle, address, c.byref(region), c.sizeof(region)))
        if region.kind != 0x1000000:  # MEM_IMAGE
            return None
        buf = c.create_unicode_buffer(1024)
        size = required(image(handle, address, buf, len(buf)))
        require(size < len(buf), "truncated image")
        path = buf.value.casefold()
        ordinal = self.known.setdefault((path, address-region.base), len(self.known)+1)
        self.modules[ordinal] = Path(path).name
        return ordinal


def calibrate(entries):
    held = threading.Event()
    entered = {k: threading.Event() for k in ("worker", "ordinary")}
    ids = {}

    def hold(name):
        ids[name] = threading.get_native_id()
        entered[name].set()
        held.wait(15)

    callback = c.WINFUNCTYPE(None, P, P, P)(lambda *_: hold("worker"))
    make = bind(kernel.CreateThreadpoolWork, P, type(callback), P, P)
    submit = bind(kernel.SubmitThreadpoolWork, None, P)
    finish = bind(kernel.WaitForThreadpoolWorkCallbacks, None, P, w.BOOL)
    destroy = bind(kernel.CloseThreadpoolWork, None, P)
    normal = threading.Thread(target=hold, args=("ordinary",))
    work = required(make(callback, None, None))
    try:
        normal.start()
        submit(work)
        require(all(event.wait(5) for event in entered.values()), "reference timeout")
        observed = snapshot(current, os.getpid())
        refs = {name: entries.token(current, observed[tid][1]) for name, tid in ids.items()}
        classify(refs["worker"], refs)
        return dict(pid=os.getpid(), refs=refs, tids=ids, images=dict(entries.modules))
    finally:
        held.set()
        finish(work, False)
        destroy(work)
        if normal.ident:
            normal.join()

class Census:
    """One metadata snapshot per acknowledged checkpoint, on the supervisor."""
    def __init__(self, child, log):
        require(isinstance(child, subprocess.Popen) and child.poll() is None and Path(child.args[0]).name in
                ("gateway_consumer.exe", "gateway_origin_control.exe", "gateway_idle_control.exe"),
                "not our live consumer")
        self.pid = child.pid
        self.log = log
        self.entries = Entries()
        self.handles = {}
        control = calibrate(self.entries)
        # Query and VM read are needed by GetMappedFileNameW. No writes,
        # debugging rights, thread context, suspension or page contents.
        open_process = bind(kernel.OpenProcess, P, D, w.BOOL, D)
        self.handle = required(open_process(0x0410, False, self.pid))
        try:
            self.born = dates(self.handle, process_times)[0]
            self.emit(pid=self.pid, created=self.born, control=control)
        except BaseException:
            close(self.handle)
            raise

    def emit(self, **data):
        print(json.dumps(data, sort_keys=True), file=self.log, flush=True)

    def record(self, ticket):
        start = timestamp()
        threads = snapshot(self.handle, self.pid)
        observed, exited = [], []
        live = set()
        for tid, (birth, address) in threads.items():
            key = lifetime(self.pid, tid, birth)
            live.add(key)
            if key not in self.handles:
                h = required(open_thread(0x0800, False, tid))
                try:
                    require(pid_of(h) == self.pid and dates(h)[0] == birth, "recycled thread")
                    self.handles[key] = h
                except BaseException:
                    close(h)
                    raise
            token = self.entries.token(self.handle, address)
            observed.append([tid, birth, token, self.entries.modules.get(token)])
        for key in self.handles.keys() - live:
            birth, end = dates(self.handles[key])
            require(birth == key[2] and end >= birth, "missing exit time")
            exited.append([key[1], birth, end])
            required(close(self.handles.pop(key)))
        self.emit(pid=self.pid, ticket=ticket, start=start, end=timestamp(), live=observed, exited=exited)

    def finish(self):
        # The child has exited. Even the coordinator must now have an OS exit time.
        ended = []
        for (_, tid, birth), h in self.handles.items():
            start, end = dates(h)
            require(start == birth and end >= start, "unretired thread after process exit")
            ended.append([tid, birth, end])
        self.emit(pid=self.pid, terminal=ended, end=dates(self.handle, process_times)[1])

    def close(self):
        results = [close(h) for h in self.handles.values()]
        results.append(close(self.handle))
        require(all(results), "observer handle close")
