# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0
"""Behavioral checks for the opt-in Linux HP0 observer. No lab evidence."""

import os
from pathlib import Path
import select
import signal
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
        records = observer_handshake([observer], root, 10)
        require(records[1]["observer_exit"] == 37, "lost failure status")
        uninstrumented = load_observation(root / "handshake-success.observation.json")
        require(uninstrumented["allocations"] is None and "allocations" in uninstrumented.unavailable,
                "unwrapped child must not report zero allocations")
        require(not (root / "handshake-failure.observation.json").exists(), "failed sample published")

        def measure(mode: str, command: str = observer):
            path = root / f"{mode}-{Path(command).name}.json"
            call = [command, "--cost-output", str(path), "--", child, mode]
            run = subprocess.run(call, check=True, capture_output=True, timeout=10)
            require(run.stdout == b"ok\n", "child stdout changed")
            result = load_observation(path)
            saved = path.read_bytes()
            retry = subprocess.run(call, capture_output=True, timeout=10)
            require(retry.returncode != 0 and path.read_bytes() == saved, "stale output overwritten")
            for key in ("cycles", "instructions", "llc_load_misses", "allocations"):
                require(result[key] is not None or key in result.unavailable, f"missing reason for {key}")
            return result

        control = measure("control")["allocations"]
        require(control is not None, "instrumented child produced no count")
        require(measure("allocate")["allocations"] == control + 16, "allocation count mismatch")
        require(measure("failure")["allocations"] == control, "failed allocation counted")

        # A separately linked binary makes the perf read contract testable on WSL.
        fixture = measure("allocate", test_observer)
        require(fixture["cycles"] == 12345678901, "lost a full-width reading")
        require(fixture["instructions"] is None, "multiplexed reading accepted")
        require(fixture["llc_load_misses"] == 0, "measured zero lost")
        require(fixture["allocations"] == control + 16, "probe and perf collection interfered")
        path = root / "failed-events.json"
        subprocess.run([test_observer, "--cost-output", str(path), "--", child, "control"],
                       env={**os.environ, "HP0_TEST_PERF_FAILURES": "1"},
                       capture_output=True, check=True, timeout=10)
        failure = load_observation(path)
        for key in ("cycles", "instructions", "llc_load_misses"):
            require(failure[key] is None and key in failure.unavailable, f"invalid event {key}")
        require(failure["allocations"] == control, "PMU failure corrupted allocation count")
        check_lifetime(root, observer)

        for mode, raw in (("short", "b'x'"), ("duplicate", "bytes(16)")):
            path = root / f"{mode}.json"
            script = f"import os; os.write(int(os.environ['GAMENET_HP0_COUNT_FD']), {raw})"
            subprocess.run([observer, "--cost-output", str(path), "--", sys.executable, "-c", script],
                           check=True, timeout=10)
            require(load_observation(path)["allocations"] is None, f"{mode} report accepted")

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
