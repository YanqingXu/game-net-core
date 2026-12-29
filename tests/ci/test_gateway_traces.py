# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""The same gateway trace checker must accept a complete run and reject mutations."""

from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from verify_gateway_traces import TraceError, verify_case, verify_mixed


TRACE = """gateway scenario=drain-idle
bound thread=9 session=1 transport=1 generation=1 request=0 bytes=0
bound thread=9 session=2 transport=2 generation=2 request=0 bytes=0
send-accepted thread=7 session=1 transport=1 generation=1 request=0 bytes=16
peer received JOINED alice peer=1 sequence=1
peer received JOINED bob peer=2 sequence=1
send-accepted thread=8 session=2 transport=2 generation=2 request=0 bytes=14
stop admitted live=2 outstanding=0 revokedReply=0
logic accepted=0 handled=0 rejectedStale=0 droppedStale=0
budget final owners=0 tasks=0 bytes=0
owners=4 peers=2 bound=2 commands=0 unicasts=2 broadcasts=0 cancelled=0 stale=0 Drained remaining=0
drain observers=3 initial=2 forced=0 backlog=0 workerExits=2
gateway finished=drain-idle
"""

# Keep a legal pending write at admission. Receipt and IOCP completion
# can occur in either order, even after a successful earlier checkpoint.
BINDING = """gateway scenario=binding
online live=0 retired=3 commands=0 broadcasts=0 cancelled=3 pending=0 bytes=0 timers=0
bound thread=9 session=1 transport=4 generation=1 request=0 bytes=0
admitted thread=9 session=1 transport=4 generation=1 request=1 bytes=4
admitted thread=9 session=1 transport=4 generation=1 request=2 bytes=4
send-accepted thread=7 session=1 transport=4 generation=1 request=0 bytes=16
peer received JOINED alice peer=4 sequence=1
handler thread=8 session=1 transport=4 generation=1 request=1 bytes=4
handler thread=8 session=1 transport=4 generation=1 request=2 bytes=4
output thread=9 session=1 transport=4 generation=1 request=1 bytes=10
output thread=9 session=1 transport=4 generation=1 request=2 bytes=10
send-accepted thread=7 session=1 transport=4 generation=1 request=1 bytes=14
peer received REPLY good peer=4 sequence=2
send-accepted thread=7 session=1 transport=4 generation=1 request=2 bytes=14
peer received REPLY next peer=4 sequence=3
stop admitted live=1 outstanding=14 revokedReply=0
logic accepted=2 handled=2 rejectedStale=0 droppedStale=0
budget final owners=0 tasks=0 bytes=0
owners=4 peers=4 bound=1 commands=2 unicasts=3 broadcasts=0 cancelled=4 stale=3 Drained remaining=0
drain observers=3 initial=1 forced=0 backlog=0 workerExits=2
gateway finished=binding
"""


class GatewayTraces(unittest.TestCase):
    def test_isolated_consumer_sources(self):
        from run_gateway_consumer import SOURCE, stage_consumer

        with tempfile.TemporaryDirectory() as tmp:
            target = Path(tmp) / "consumer"
            stage_consumer(target)
            expected = {p.name for p in SOURCE.iterdir()
                        if p.name == "CMakeLists.txt" or p.suffix in (".h", ".cpp")}
            self.assertTrue({"CMakeLists.txt", "BulkFrame.h", "BulkFrameTest.cpp"} <= expected)
            self.assertEqual({p.name for p in target.iterdir()}, expected)
            for name in expected:
                self.assertEqual((target / name).read_bytes(), (SOURCE / name).read_bytes())

    def test_positive(self):
        verify_case("drain-idle", TRACE)
        verify_case("binding", BINDING)

    def test_online_checkpoint_precedes_reuse(self):
        marker = BINDING.splitlines(keepends=True)[1]
        for replacement in ("", marker * 2, marker.replace("retired=3", "retired=2"),
                            marker.replace("timers=0", "timers=1")):
            with self.subTest(replacement=replacement), self.assertRaisesRegex(TraceError, "online"):
                verify_case("binding", BINDING.replace(marker, replacement))
        late = BINDING.replace(marker, "").replace("stop admitted", marker + "stop admitted")
        with self.assertRaisesRegex(TraceError, "probe"):
            verify_case("binding", late)

    def test_duplicate_receipt(self):
        receipt = "peer received JOINED bob peer=2 sequence=1\n"
        with self.assertRaisesRegex(TraceError, "receipt"):
            verify_case("drain-idle", TRACE.replace(receipt, receipt * 2))

    def test_wrong_generation(self):
        with self.assertRaisesRegex(TraceError, "binding"):
            verify_case("drain-idle", TRACE.replace("generation=2 request=0 bytes=14",
                                                     "generation=1 request=0 bytes=14"))

    def test_missing_terminal(self):
        with self.assertRaisesRegex(TraceError, "terminal"):
            verify_case("drain-idle", TRACE.replace("drain observers=3", "missing"))

    def test_stop_and_cleanup_are_unique_and_reconciled(self):
        stop = "stop admitted live=2 outstanding=0 revokedReply=0\n"
        budget = "budget final owners=0 tasks=0 bytes=0\n"
        for original, changed, reason in (
            (stop, "", "stop admission"),
            (stop, stop * 2, "stop admission"),
            ("outstanding=0", "outstanding=1", "stop backlog"),
            (budget, "budget final owners=0 tasks=1 bytes=100\n" + budget, "budget"),
            (budget, budget.replace("owners=0", "owners=2"), "budget"),
            ("peers=2 bound=2", "peers=9 bound=0", "cleanup"),
            ("cancelled=0 stale=0", "cancelled=9 stale=7", "cleanup"),
            ("commands=0 unicasts=2", "commands=1 unicasts=1", "cleanup"),
            ("owners=4", "owners=4 Drained remaining=2\nowners=4", "cleanup"),
        ):
            with self.subTest(changed=changed), self.assertRaisesRegex(TraceError, reason):
                verify_case("drain-idle", TRACE.replace(original, changed))

    def test_lost_send(self):
        with self.assertRaisesRegex(TraceError, "send"):
            verify_case("drain-idle", TRACE.replace("send-accepted thread=7", "missing"))

    def test_lost_logic_terminal(self):
        with self.assertRaisesRegex(TraceError, "logic terminal"):
            verify_case("drain-idle", TRACE.replace("logic accepted=", "missing"))

    def test_lost_pending_batch(self):
        with self.assertRaisesRegex(TraceError, "batch"):
            verify_case("pending-stop", """gateway scenario=pending-stop
peer received CAST pending peer=2 sequence=1
pending handler-stop accepted=3 queued=1 broadcastTasks=1 broadcastBytes=16
pending scheduled=2 sent=1 offline=1 tasks=0 bytes=0 sessionShutdown=1 Drained remaining=0
gateway finished=pending-stop
""")

    def test_partial_cycle(self):
        with self.assertRaisesRegex(TraceError, "cycle"):
            verify_mixed(["mixed cycle=1\n", *TRACE.splitlines(True),
                          "mixed completed=1 elapsed_ms=1800001\n"], 1800)

    def test_empty_or_incomplete_run(self):
        for log in ([], ["mixed cycle=1\n"], ["mixed cycle=1\n", *TRACE.splitlines(True)]):
            with self.assertRaises(TraceError):
                verify_mixed(log, 1800)


if __name__ == "__main__":
    unittest.main()
