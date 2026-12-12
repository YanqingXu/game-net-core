#!/usr/bin/env python3
# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0
"""Negative control for a first-flight ACK hint on an accepted loopback socket."""

from socket import AF_INET, IPPROTO_TCP, SOCK_STREAM, TCP_NODELAY, TCP_QUICKACK, socket
from statistics import median
from time import monotonic_ns
import json


def split_request(listener, hint, nodelay):
    with socket(AF_INET, SOCK_STREAM) as peer:
        peer.settimeout(2)
        peer.setsockopt(IPPROTO_TCP, TCP_NODELAY, nodelay)
        peer.connect(listener.getsockname())
        owner, _ = listener.accept()
        with owner:
            owner.settimeout(2)
            if hint:
                owner.setsockopt(IPPROTO_TCP, TCP_QUICKACK, 0)
            # The application cannot echo until the second half arrives. Read
            # the first half before the second write to force two TCP sends.
            def receive(sock, n):
                data = bytearray()
                while len(data) < n:
                    part = sock.recv(n - len(data))
                    if not part:
                        raise EOFError("premature close")
                    data.extend(part)
                return data
            peer.sendall(b"x" * 32)
            first = receive(owner, 32)
            start = monotonic_ns()
            peer.sendall(b"y" * 32)
            rest = receive(owner, 32)
            elapsed = (monotonic_ns() - start) / 1000
            owner.sendall(first + rest)
            if receive(peer, 64) != b"x" * 32 + b"y" * 32:
                raise ValueError("bad echo")
            return elapsed


def collect():
    with socket(AF_INET, SOCK_STREAM) as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(2)
        listener.settimeout(2)
        data = {}
        for pair in range(13):
            for nodelay in (False, True):
                for hint in ((False, True) if pair % 2 else (True, False)):
                    value = split_request(listener, hint, nodelay)
                    if pair:
                        key = f"nodelay={int(nodelay)},hint={int(hint)}"
                        data.setdefault(key, []).append(value)
        return dict(unit="us", values=data, medians={k: median(v) for k, v in data.items()})


if __name__ == "__main__":
    print(json.dumps(collect(), indent=2))
