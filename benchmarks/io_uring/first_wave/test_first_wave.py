#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

import io
import unittest

import first_wave as fw


class FirstWave(unittest.TestCase):
    def test_compare_each_wave_with_its_own_99_followers(self):
        series = [1000000] * 100
        for repeat in range(4):
            series.extend([100 * repeat + 8] + [100 * repeat] * 99)
        self.assertEqual(fw.contrast(series), 8)
        self.assertRaises(ValueError, fw.contrast, series[:-1])

    def test_replaced_routes_rotate_and_fixed_positions_cancel(self):
        samples = []
        for i in range(500):
            start = (i // 100 - 1) * 64
            samples.append([j + 1 + 100 * (i >= 100 and i % 100 == 0 and start <= j < start + 64)
                            for j in range(256)])
        fields = fw.route_deltas(samples)
        self.assertAlmostEqual(fields["new_us"], 6.4)
        self.assertEqual(fields["kept_us"], 0)
        self.assertAlmostEqual(fields["all_calls_us"], 6.4)
        self.assertRaises(ValueError, fw.route_deltas, samples[:-1])

    def test_stack_partition_uses_half_open_send_windows(self):
        text = """    17/17  1.000000010: cpu-clock:
               a io_issue_sqe+0x5 ([kernel.kallsyms])
               b gamenet::IoUringEventLoopPumpImpl::driveOneTurn()+0x12 (/tmp/test)

    17/18  1.000000020: cpu-clock:
               c tcp_sendmsg+0x8 ([kernel.kallsyms])

    17/18  1.000000030: cpu-clock:
               c tcp_sendmsg+0x8 ([kernel.kallsyms])

    17/17  1.000000041: cpu-clock:
               e idle (/tmp/test)

"""
        # Only one of the two TCP samples belongs to a send window.
        groups = fw.stack_groups(io.StringIO(text), [(1000000010, 1000000030, True),
                                                     (1000000040, 1000000050, False)])
        self.assertEqual(groups["first-owner"]["samples"], 1)
        self.assertEqual(groups["first-owner"]["kernel"], 1)
        self.assertEqual(groups["first-peer"]["tcp_send"], 1)
        self.assertEqual(groups["later-owner"]["samples"], 1)
        self.assertNotIn("later-peer", groups)

    def test_reject_missing_or_misattributed_calls(self):
        self.assertRaises(ValueError, fw.read_calls, b"bad", [100] * 500)
        self.assertRaises(ValueError, fw.read_calls, b"\0" * (16 * 128000), [100] * 500)

    def test_counterbalanced_plan(self):
        rows = list(fw.plan(1))
        self.assertEqual(len(rows), 52)
        self.assertEqual(len(set(rows)), 52)
        for mode in fw.MODES:
            for pos in range(4):
                self.assertEqual(sum(rows[i * 4 + pos][1] == mode for i in range(1, 13)), 3)


if __name__ == "__main__":
    unittest.main()
