# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""The same gateway trace checker must accept a complete run and reject mutations."""

from pathlib import Path
import sys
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


class GatewayTraces(unittest.TestCase):
    def test_positive(self):
        verify_case("drain-idle", TRACE)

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
