#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0
import unittest

from ack_pair import pairs, guard, contrast


class AckPair(unittest.TestCase):
    def test_balanced_source_order(self):
        for repeat in (1, 2):
            rows = list(pairs(repeat))
            self.assertEqual(len(rows), 62)
            for mode, count in (("control", 12), ("send", 12), ("fragment", 4)):
                selected = [arm for trial, case, arm in rows if trial and case == mode]
                self.assertEqual(selected[::2].count("baseline"), count // 2)
                self.assertEqual(selected[1::2].count("hint"), count // 2)

    def test_safety_veto_survives_a_faster_echo(self):
        self.assertFalse(guard(200, 41000))
        self.assertTrue(guard(20, 30))

    def test_preserve_paired_quantities(self):
        self.assertEqual(contrast(200, 140, "first_p99_us"), -60)
        self.assertAlmostEqual(contrast(200, 140, "p999_us"), -30)
        self.assertRaises(ValueError, contrast, 0, 0, "p999_us")


if __name__ == "__main__":
    unittest.main()
