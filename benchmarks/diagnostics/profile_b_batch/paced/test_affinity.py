# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0
"""Exercise the two-arm schedule and rejection of incomplete or misbound data."""
from copy import deepcopy
import unittest

from affinity import plan, check_schedule, check_placement

CPUS = [1, 4, 6, 8]
PORTS = [7100, 7101, 7102, 7103]


class Tests(unittest.TestCase):
    def test_schedule(self):
        rows = plan()
        self.assertEqual(len(rows), 216)
        for i, row in enumerate(rows):
            row.update(begin_ns=i*2+1, end_ns=i*2+2, binary=row["arm"])
        binaries = {"lazy": "lazy", "cache1": "cache1"}
        check_schedule(rows, binaries)
        for mode in ("paced", "slow"):
            for session in range(1, 7):
                seq = [r["arm"] for r in rows if r["session"] == session and
                       r["scenario"] == mode and r["pair"]]
                self.assertEqual(len(seq), 16)
                groups = [seq[i:i+4] for i in range(0, 16, 4)]
                self.assertEqual(groups.count(["lazy", "cache1", "cache1", "lazy"]), 2)
                self.assertEqual(groups.count(["cache1", "lazy", "lazy", "cache1"]), 2)
        with self.assertRaises(ValueError):
            check_schedule(rows[:-1], binaries)
        for key, val in (("begin_ns", 1), ("binary", "other"), ("pair", 15),
                         ("session", 9), ("slot", 3), ("seq", 1)):
            altered = deepcopy(rows)
            altered[3][key] = val
            with self.assertRaises(ValueError):
                check_schedule(altered, binaries)

    def test_analysis(self):
        from paired_stats import SUMMARY, analyze
        import csv
        import tempfile
        from pathlib import Path
        rows = plan()
        for r in rows:
            v = (10 if r["arm"] == "lazy" else 5) if r["pair"] else 10000
            r.update({k: v for k in SUMMARY})
        with tempfile.TemporaryDirectory() as folder:
            out = Path(folder)
            analyze(rows, out)
            with (out/"effects.csv").open() as f:
                effects = list(csv.DictReader(f))
            self.assertEqual(len(effects), 8)
            for row in effects:
                self.assertEqual(int(row["n"]), 48)
                self.assertEqual(int(row["lower"]), 48)
                for key in ("ratio", "ab", "ba", "lo", "hi", "balanced", "session_6"):
                    self.assertEqual(float(row[key]), 0.5)
            with self.assertRaises(ValueError):
                analyze(rows[1:], out)
            rows[4]["arm"], rows[5]["arm"] = rows[5]["arm"], rows[4]["arm"]
            with self.assertRaises(ValueError):
                analyze(rows, out)

    def test_roles(self):
        stats = {"sockets": [{"port": p} for p in PORTS]}
        cpus = CPUS + [CPUS[0]]*4
        data = dict(scenario="slow", slow_port=7100, start_cpu=cpus, end_cpu=cpus,
                    tids=list(range(11, 19)), client_ports=PORTS,
                    owner_ports=[7100, 7102, 7101, 7103])
        check_placement(data, stats, CPUS)
        for key, val in (("start_cpu", [1]*8), ("end_cpu", [4]*8), ("tids", [1]*8),
                         ("client_ports", PORTS[::-1]), ("owner_ports", PORTS),
                         ("slow_port", 7102)):
            with self.assertRaises(ValueError):
                check_placement(dict(data, **{key: val}), stats, CPUS)


if __name__ == "__main__":
    unittest.main()
