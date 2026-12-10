#!/usr/bin/env python3
"""Minimal client for the synthetic e200 SIL fixture socket.

This talks to machine e200-fixture only. It is not an MCU harness.
"""

import argparse
import json
import socket
import sys


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("path", help="Unix socket path")
    parser.add_argument("--advance-ns", type=int, default=0)
    parser.add_argument("--level", type=int, choices=(0, 1))
    args = parser.parse_args()

    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    sock.connect(args.path)
    fp = sock.makefile("rwb", buffering=0)
    seq = 1

    def transact(msg: dict) -> dict:
        nonlocal seq
        msg = {"v": 1, "session": "e200-fixture", "seq": seq, "time_ns": 0, **msg}
        seq += 1
        fp.write((json.dumps(msg) + "\n").encode())
        line = b""
        while not line.endswith(b"\n"):
            chunk = fp.read(1)
            if not chunk:
                raise SystemExit("socket closed")
            line += chunk
        return json.loads(line.decode())

    hello = transact({"op": "hello", "session": "x"})
    print(json.dumps(hello))
    if args.level is not None:
        print(json.dumps(transact({
            "op": "drive_gpio",
            "pin": "NET0",
            "level": args.level,
        })))
    if args.advance_ns:
        print(json.dumps(transact({
            "op": "advance_time",
            "delta_ns": args.advance_ns,
        })))
    return 0


if __name__ == "__main__":
    sys.exit(main())
