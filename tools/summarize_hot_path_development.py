#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Replay a development ledger and count missing observations by reason."""

from __future__ import annotations

import argparse
from collections import Counter
import json
from pathlib import Path
import sys
from typing import Any

from hot_path_cost_common import require, sha256_file
from validate_hot_path_cost import validate_manifest


def coverage(keys: list[str], samples: list[dict[str, Any]]) -> dict[str, Any]:
    result = {}
    for key in keys:
        missing = Counter(sample["unavailable"][key] for sample in samples if sample["costs"][key] is None)
        result[key] = {"observed": len(samples) - sum(missing.values()), "missing": dict(missing)}
    return result


def check_identity(manifest: dict[str, Any], commit: str) -> None:
    require(manifest["evidence_class"] == "development" and manifest["promotion_eligible"] is False,
            "expected a development ledger")
    require(manifest["identity"]["commit_sha"] == commit, "unexpected commit")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--commit-sha", required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    inventory = Path(__file__).resolve().parents[1] / "benchmarks/hot_path_cost_inventory.json"
    try:
        manifest = validate_manifest(args.input, inventory, require_fixed_lab=False)
        check_identity(manifest, args.commit_sha)
        counts = {
            s["key"]: coverage(s["required_costs"], s["samples"]) for s in manifest["scenarios"]
        }
        observed = sum(item["observed"] for scenario in counts.values() for item in scenario.values())
        missing = len(manifest["missing_required_costs"])
        result = {
            "schema": "gamenet.hot_path_development_coverage.v1",
            "promotion_eligible": False,
            "identity": manifest["identity"],
            "sampling": manifest["sampling"],
            "ledger_sha256": sha256_file(args.input),
            "inventory_sha256": sha256_file(inventory),
            "observed": observed, "missing": missing, "required": observed + missing,
            "scenarios": counts,
        }
        with args.output.open("x", encoding="utf-8") as stream:
            stream.write(json.dumps(result, indent=2) + "\n")
        print(f"Development observations: {observed}/{observed + missing}, missing {missing}")
    except (OSError, ValueError) as error:
        print(f"HP0 diagnostic rejected: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
