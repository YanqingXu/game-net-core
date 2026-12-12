#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Check paired native Send evidence without running a benchmark."""

import json
from pathlib import Path
import tempfile
import unittest

import summarize_send_native as stats
from verify_send_native import plan


class EvidenceTests(unittest.TestCase):
    def test_two_opposite_orders(self):
        one, two = (list(plan(i)) for i in (1, 2))
        self.assertEqual(len(set(one)), 150)
        self.assertEqual(len(set(two)), 150)
        for a, b in zip(one, two):
            self.assertEqual(a[:2], b[:2])
            self.assertNotEqual(a[2], b[2])
        for kind in stats.METRICS:
            order = [arm for mode, pair, arm in one if mode == kind and pair]
            self.assertEqual(order[::2].count("baseline"), 12)
            self.assertEqual(order[::2].count("candidate"), 12)

    def test_missing_trials_and_warmup(self):
        rows = [dict(kind=k, pair=i, arm=a,
                     metrics=dict.fromkeys(stats.METRICS[k], 1 if i else 999))
                for k, i, a in plan(1)]
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "summary.json"

            def read(trials):
                path.write_text(json.dumps(dict(repeat=1, trials=trials)), encoding="utf-8")
                return stats.read_run(path, 1)

            groups = read(rows)
            for pairs in groups.values():
                self.assertEqual(len(pairs), stats.PAIRS)
                self.assertTrue(all(v["baseline"]["p99_us"] == 1 for _, v in pairs))
            for invalid in (rows[:-1], rows[:2] + rows, rows[:2] + rows[:2] + rows[4:]):
                with self.assertRaises(ValueError):
                    read(invalid)

    def test_waves_and_paired_effect(self):
        valid = dict.fromkeys(stats.METRICS["churn"], 1)
        valid.update(wave1_us=5, wave2_us=9, wave3_us=3, wave4_us=2,
                     first_wave_us=5, later_median_us=3, slowest_retirement_us=9)
        stats.check_metrics("churn", valid)
        for key, bad in (("first_wave_us", 9), ("later_median_us", 2),
                         ("slowest_retirement_us", 5), ("wave4_us", float("nan"))):
            with self.assertRaises(ValueError):
                stats.check_metrics("churn", {**valid, key: bad})

        # A ratio of aggregate medians would give zero for these three pairs.
        pairs = [("baseline", {"baseline": {"p99_us": a}, "candidate": {"p99_us": b}})
                 for a, b in ((1, 2), (2, 4), (100, 1))]
        result = stats.summarize(pairs, "p99_us")
        self.assertEqual(result[3], "100.000000")
        self.assertEqual(result[-2:], [2, 2])


if __name__ == "__main__":
    unittest.main()
