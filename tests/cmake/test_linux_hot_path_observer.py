# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0
"""Behavioral checks for the opt-in Linux HP0 observer. No lab evidence."""

import os
from pathlib import Path
import select
import signal
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from hot_path_cost_common import load_observation, require
from preflight_hot_path_cost import observer_handshake


def check_lifetime(root: Path, observer: str) -> None:
    path = root / "interrupted.json"
    cmd = [observer, "--cost-output", str(path), "--", sys.executable, "-c"]
    killed = subprocess.run([*cmd, "import os, signal; os.kill(os.getpid(), signal.SIGTERM)"],
                            timeout=10, check=False)
    require(killed.returncode == 128 + signal.SIGTERM and not path.exists(),
            "child signal lost or partial sample published")
    # Simulate the ledger timing out. A pidfd stays tied to the same process
    # even if the child is immediately reaped or its numeric PID is recycled.
    script = "import os,time; print(os.getpid(), flush=True); time.sleep(30)"
    with subprocess.Popen([*cmd, script], stdout=subprocess.PIPE) as parent:
        try:
            require(select.select([parent.stdout], [], [], 5)[0], "child never started")
            pidfd = os.pidfd_open(int(parent.stdout.readline()))
            try:
                parent.kill()
                parent.wait(timeout=5)
                require(select.select([pidfd], [], [], 5)[0], "observer left child running")
                require(not path.exists(), "observer published an interrupted sample")
            finally:
                os.close(pidfd)
        finally:
            if parent.poll() is None:
                parent.kill()


def main(observer: str, child: str, test_observer: str) -> None:
    with tempfile.TemporaryDirectory() as folder:
        root = Path(folder)
        # A fixture supplied as --observer-command must not start a benchmark
        # or pass the standard handshake with fabricated hardware counts.
        for command, option in ((test_observer, "--cost-output"),
                                (observer, "--fixture-cost-output")):
            path = root / "wrong-interface.json"
            wrong = subprocess.run([command, option, str(path), "--", child, "control"],
                                   capture_output=True, timeout=10)
            require(wrong.returncode == 2 and not wrong.stdout and not path.exists(),
                    "test fixture and real observer interfaces must be isolated")

        records = observer_handshake([observer], root, 10)
        require(records[1]["observer_exit"] == 37, "lost failure status")
        uninstrumented = load_observation(root / "handshake-success.observation.json")
        for key in ("allocations", "copied_bytes"):
            require(uninstrumented[key] is None and key in uninstrumented.unavailable,
                    f"unwrapped child reported {key}")
        require(not (root / "handshake-failure.observation.json").exists(), "failed sample published")

        def measure(mode: str, command: str = observer):
            path = root / f"{mode}-{Path(command).name}.json"
            option = "--fixture-cost-output" if command == test_observer else "--cost-output"
            call = [command, option, str(path), "--", child, mode]
            run = subprocess.run(call, check=True, capture_output=True, timeout=10)
            require(run.stdout == b"ok\n", "child stdout changed")
            result = load_observation(path)
            saved = path.read_bytes()
            retry = subprocess.run(call, capture_output=True, timeout=10)
            require(retry.returncode != 0 and path.read_bytes() == saved, "stale output overwritten")
            for key in ("cycles", "instructions", "llc_load_misses", "allocations",
                        "copied_bytes", "syscalls", "wakeups"):
                require(result[key] is not None or key in result.unavailable, f"missing reason for {key}")
            return result

        baseline = measure("control")
        control = baseline["allocations"]
        require(control is not None, "instrumented child produced no count")
        require(measure("allocate")["allocations"] == control + 16, "allocation count mismatch")
        require(measure("failure")["allocations"] == control, "failed allocation counted")
        copied = measure("copy")
        require(copied["allocations"] == control, "copy changed allocation count")
        require(copied["copied_bytes"] == baseline["copied_bytes"] + 44,
                "missing worker memcpy or overlapping memmove")

        # A separately linked binary makes the perf read contract testable on WSL.
        fixture = measure("allocate", test_observer)
        require(fixture["cycles"] == 12345678901, "lost a full-width reading")
        require(fixture["instructions"] is None, "multiplexed reading accepted")
        require(fixture["llc_load_misses"] == 0, "measured zero lost")
        require(fixture["syscalls"] == 101 and fixture["wakeups"] == 23,
                "kernel event selection or tracepoint flags incorrect")
        require(fixture["allocations"] == control + 16, "probe and perf collection interfered")
        path = root / "failed-events.json"
        subprocess.run([test_observer, "--fixture-cost-output", str(path), "--", child, "control"],
                       env={**os.environ, "HP0_TEST_PERF_FAILURES": "1"},
                       capture_output=True, check=True, timeout=10)
        failure = load_observation(path)
        for key in ("cycles", "instructions", "llc_load_misses", "syscalls", "wakeups"):
            require(failure[key] is None and key in failure.unavailable, f"invalid event {key}")
        require("perf_event_open" in failure.unavailable["syscalls"], "tracepoint denial hidden")
        require("tracefs" in failure.unavailable["wakeups"], "invalid tracepoint ID accepted")
        path = root / "no-access.json"
        subprocess.run([test_observer, "--fixture-cost-output", str(path), "--", child, "control"],
                       env={**os.environ, "HP0_TEST_TRACE_DENIED": "1"},
                       capture_output=True, check=True, timeout=10)
        limited = load_observation(path)
        require(limited["syscalls"] is None and "tracefs" in limited.unavailable["syscalls"]
                and limited["wakeups"] == 23, "tracepoint discovery failures must be independent")
        require(failure["allocations"] == control, "PMU failure corrupted allocation count")
        check_lifetime(root, observer)

        zero = struct.pack("=QQQ", 0x48503050524F4202, 0, 0)
        for mode, raw in (("short", zero[:-1]), ("legacy", bytes(8)), ("bad-magic", bytes(24)),
                          ("duplicate", zero * 2), ("zero", zero)):
            path = root / f"{mode}.json"
            script = f"import os; os.write(int(os.environ['GAMENET_HP0_COUNT_FD']), {raw!r})"
            subprocess.run([observer, "--cost-output", str(path), "--", sys.executable, "-c", script],
                           check=True, timeout=10)
            report = load_observation(path)
            expected = 0 if mode == "zero" else None
            require(report["allocations"] == report["copied_bytes"] == expected,
                    f"{mode} report decoded incorrectly")

        failed = root / "exec.json"
        result = subprocess.run([observer, "--cost-output", str(failed), "--", str(root / "absent")],
                                capture_output=True, timeout=10)
        require(result.returncode != 0 and not failed.exists(), "exec failure concealed")
    print("Linux HP0 observer contract passed")


if __name__ == "__main__":
    binaries = Path(sys.argv[1]).resolve()
    main(str(binaries / "gamenet_linux_hot_path_observer"),
         str(binaries / "gamenet_hp0_allocation_child"),
         str(binaries / "gamenet_hp0_observer_test_double"))
