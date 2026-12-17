#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Revalidate downloaded native HP0 ledgers before indexing one workflow attempt."""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Any

from hot_path_cost_common import require, sha256_file
from validate_hot_path_cost import load_json, validate_manifest


def build_index(root: Path, inventory: Path, commit: str, run_id: int, attempt: int) -> dict[str, Any]:
    require(run_id > 0 and attempt > 0, "invalid workflow run or attempt")
    context = f"github-actions-fixed-lab/{run_id}/{attempt}"
    inventory_hash = sha256_file(inventory)
    ledgers = {}
    for platform in ("linux", "windows"):
        path = root / platform / "ledger/hot-path-cost.json"
        digest = sha256_file(path)
        manifest = validate_manifest(path, inventory, require_fixed_lab=True)
        require(sha256_file(path) == digest, f"{platform}: ledger changed during validation")
        identity = manifest["identity"]
        require(identity["platform"] == platform, f"{platform}: wrong platform")
        require(identity["commit_sha"] == commit, f"{platform}: checkout mismatch")
        require(manifest["environment"]["command_context"] == context,
                f"{platform}: workflow run or attempt mismatch")
        report = root / platform / "preflight/preflight.json"
        preflight = load_json(report, f"{platform} preflight")
        expected = {
            "schema": "gamenet.hot_path_preflight.v1", "status": "ready", "blockers": [],
            "commit_sha": commit, "inventory_sha256": inventory_hash, "working_tree": "clean",
            "runner_id": identity["runner_id"], "frequency_policy": manifest["environment"]["frequency_policy"],
            "executables": manifest["executables"], "observer": manifest["observer"],
        }
        for field, value in expected.items():
            require(preflight.get(field) == value, f"{platform}: preflight mismatch for {field}")
        host = preflight.get("observed_host")
        require(isinstance(host, dict) and host.get("platform") == platform and host.get("wsl") is False,
                f"{platform}: inconsistent preflight host")
        ledgers[platform] = {
            "artifact": f"hot-path-{platform}-{commit}-{run_id}-{attempt}",
            "preflight_sha256": sha256_file(report),
            "manifest_sha256": digest,
            "backend": identity["backend"],
            "runner_id": identity["runner_id"],
            "samples_per_scenario": manifest["sampling"]["recorded_samples_per_scenario"],
        }
    return {
        "schema": "gamenet.hot_path_pair.v1",
        "commit_sha": commit,
        "inventory_sha256": inventory_hash,
        "run_id": run_id,
        "run_attempt": attempt,
        "ledgers": ledgers,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", required=True, type=Path)
    parser.add_argument("--commit-sha", required=True)
    parser.add_argument("--run-id", required=True, type=int)
    parser.add_argument("--attempt", required=True, type=int)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    inventory = Path(__file__).resolve().parents[1] / "benchmarks/hot_path_cost_inventory.json"
    try:
        index = build_index(args.root, inventory, args.commit_sha, args.run_id, args.attempt)
        with args.output.open("x", encoding="utf-8") as stream:
            stream.write(json.dumps(index, indent=2) + "\n")
    except (ValueError, OSError) as error:
        print(f"HP0 pair rejected: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
