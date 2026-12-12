#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0
"""Run one independent Profile B diagnostic on the local host."""
import json
import platform
import subprocess
import sys
from pathlib import Path

from analyze import digest, load_scenario, schedule, validate


def main(repo, binaries, out):
    spec = load_scenario(repo)
    hashes = {f"{phase}-{arm}": digest(binaries / f"{phase}-{arm}")
              for phase, block, _, arm in schedule() if block == 0}
    for phase in ("trace", "timing"):
        (out / phase).mkdir()
    metadata = dict(kernel=platform.release(), machine=platform.machine(),
                    binary_sha256=hashes, arguments=spec["arguments"])
    (out / "measurement.json").write_text(json.dumps(metadata, indent=2) + "\n")
    for phase, block, slot, arm in schedule():
        binary = binaries / f"{phase}-{arm}"
        if digest(binary) != hashes[binary.name]:
            raise ValueError(f"binary drift in {binary}")
        name = f"{block:02d}-{slot}-{arm}"
        raw = out / phase / (name + ".json")
        log = raw.with_suffix(".stderr")
        with raw.open("wb") as stdout, log.open("wb") as stderr:
            subprocess.run([binary, *spec["arguments"]], stdout=stdout, stderr=stderr,
                           check=True, timeout=90)
        result = validate(raw, spec, phase)
        print(phase, name, result["messages_per_second"], flush=True)


if __name__ == "__main__":
    main(*(Path(arg).resolve() for arg in sys.argv[1:]))
