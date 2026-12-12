#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Portable tests for per-round Hub scheduling evidence."""

import unittest

import hub_scheduler as probe
from hub_scheduler_table import wave_contrast


class SchedulerTests(unittest.TestCase):
    def test_balanced_runs_exclude_warmup(self):
        for repeat in (1, 2):
            plan = list(probe.plan(repeat))
            self.assertEqual(len(plan), 78)
            self.assertEqual(len(set(plan)), 78)
            for mode in probe.MODES:
                scored = [arm for pair, name, arm in plan if pair and name == mode]
                self.assertEqual(scored[::2].count("baseline"), 6)
                self.assertEqual(scored[::2].count("candidate"), 6)

    def test_nearest_rank_and_round_barrier(self):
        rtt = [100] * 256 + [10] * (128000 - 256)
        metrics = dict(p50_latency_us=10, p99_latency_us=10, p999_latency_us=100)
        self.assertEqual(probe.tail_rounds(rtt, metrics), {0: 256})
        metrics["p999_latency_us"] = 99
        with self.assertRaises(ValueError):
            probe.tail_rounds(rtt, metrics)

    def test_independent_clocks_and_boundary_charges(self):
        start = (100, 110, 10, 20, 1, 20, 30, 2)
        stop = (210, 220, 60, 170, 2, 95, 30, 2)
        # A wait charged on reschedule can have begun before this window.
        result = probe.interval(start, stop)
        self.assertEqual(result["wall"], 100)
        self.assertEqual(result["owner_cpu"], 50)
        self.assertEqual(result["owner_wait"], 150)
        self.assertEqual(result["peer_cpu"], 75)
        self.assertEqual(result["peer_wait"], 0)
        with self.assertRaises(ValueError):
            probe.interval(stop, start)
        with self.assertRaises(ValueError):
            probe.interval(start, (210, 220, 60, 19, 2, 95, 30, 2))

    def test_control_stays_in_block_and_excludes_all_tail_rounds(self):
        times = list(range(100)) + list(range(1000, 1100))
        controls = probe.matched_rounds([0, 1, 102], times)
        self.assertEqual(controls, [50, 50, 150])

    def test_counter_calibration_rejects_unavailable_wait(self):
        probe.check_calibration([[50000, 1000, 3], [40000, 5000, 4]])
        with self.assertRaises(ValueError):
            probe.check_calibration([[50000, 0, 3], [40000, 0, 4]])

    def test_first_round_is_compared_with_its_own_wave(self):
        data = [9999] * 100
        for first, later in [(12, 10), (95, 90), (600, 590), (110, 1000)]:
            data.extend([first] + [later] * 99)
        # Median of paired differences is independent of the initial block.
        self.assertEqual(wave_contrast(data), (102.5, 340, 3.5))
        with self.assertRaises(ValueError):
            wave_contrast(data[:-1])


if __name__ == "__main__":
    unittest.main()
