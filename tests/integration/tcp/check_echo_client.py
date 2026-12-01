# Copyright 2026 Yanqing Xu
# SPDX-License-Identifier: Apache-2.0

"""Exercise the command-line client with an independent loopback peer."""

import argparse
import os
import socket
import subprocess


def check_case(client, label, message, reply, expected_exit):
    request = message.encode("ascii")
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(10)
        port = listener.getsockname()[1]
        proc = subprocess.Popen(
            [client, "127.0.0.1", str(port), message],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        try:
            peer, _ = listener.accept()
            with peer:
                peer.settimeout(10)
                received = bytearray()
                while len(received) < len(request):
                    chunk = peer.recv(len(request) - len(received))
                    if not chunk:
                        raise AssertionError(f"{label}: EOF during request")
                    received.extend(chunk)
                if received != request:
                    raise AssertionError(f"{label}: wrong request bytes")
                if reply:
                    peer.sendall(reply)
                if label == "truncated":
                    peer.shutdown(socket.SHUT_WR)
                out, err = proc.communicate(timeout=10)
                if peer.recv(1):
                    raise AssertionError(f"{label}: unexpected extra request bytes")
        finally:
            if proc.poll() is None:
                proc.kill()
            proc.wait()

    lines = out.splitlines()
    if proc.returncode != expected_exit or b"timed out" in err:
        raise AssertionError(
            f"{label}: exit={proc.returncode}, stdout line lengths="
            f"{[len(line) for line in lines]}, stderr={err!r}"
        )
    if not lines or lines[0] != f"connected 127.0.0.1:{port}".encode():
        raise AssertionError(f"{label}: missing connection notification")
    payload_lines = lines[1:]
    if payload_lines and payload_lines[-1] == b"disconnected":
        payload_lines.pop()
    if payload_lines != ([request] if expected_exit == 0 else []):
        raise AssertionError(f"{label}: wrong reply on stdout")
    print(f"PASS {label}: {len(request)} request bytes, {len(reply)} peer bytes, "
          f"client exit {proc.returncode}, peer observed EOF")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("client", help="path to the built echo_client executable")
    args = parser.parse_args()
    # Exceed one initial read (4 KiB on IOCP, 1 KiB + 64 KiB on epoll)
    # without depending on a sleep between writes or TCP packet boundaries.
    size = 12 * 1024 if os.name == "nt" else 96 * 1024
    message = "".join(f"{index:08x}" for index in range(size // 8))
    check_case(args.client, "segmented", message, message.encode(), 0)
    check_case(args.client, "truncated", "prefix-suffix", b"prefix-", 1)
    check_case(args.client, "mismatch", "ping", b"pang", 1)
    check_case(args.client, "empty", "", b"", 0)


if __name__ == "__main__":
    main()
