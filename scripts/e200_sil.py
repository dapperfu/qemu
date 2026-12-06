#!/usr/bin/env python3
#
# Client and command line harness for the software-in-the-loop bridge of
# the e200 machines (hw/misc/e200_sil.c, docs/system/ppc/e200-sil.rst).
# e200 fork only; not for upstream (docs/devel/code-provenance.rst).
#
#   e200_sil.py --socket PATH pins             the pins that have a net
#   e200_sil.py --socket PATH read PIN         the level of a pin
#   e200_sil.py --socket PATH drive PIN 0|1|z  put a level on a pin
#   e200_sil.py --socket PATH analog PIN MV    millivolts on an input
#   e200_sil.py --socket PATH watch [--seconds S]
#                                              print the pin changes of a
#                                              machine that runs
#   e200_sil.py --socket PATH step TIME        stop the machine if it
#                                              runs, let it run for TIME
#                                              (250ms, 10us, 1s) and print
#                                              the pin changes
#   e200_sil.py --socket PATH realtime         let the machine run again
#   e200_sil.py --socket PATH reset
#
# SPDX-License-Identifier: GPL-2.0-or-later

import argparse
import json
import socket
import sys
import time

VERSION = 1
UNITS = {'ns': 1, 'us': 1000, 'ms': 1000000, 's': 1000000000}


class BridgeError(Exception):
    """The bridge refused a request."""

    def __init__(self, msg):
        super().__init__('%s: %s' % (msg['code'], msg['message']))
        self.code = msg['code']


class Bridge:
    """A connection to the bridge on a Unix socket.

    Every message that is not the answer to a request goes to on_event,
    which by default keeps the levels of the pins in self.levels, by net
    where the pin has one and by name otherwise.
    """

    def __init__(self, path, timeout=30, connect_timeout=5):
        self.sock = socket.socket(socket.AF_UNIX)
        deadline = time.monotonic() + connect_timeout
        while True:
            try:
                self.sock.connect(path)
                break
            except OSError:
                if time.monotonic() > deadline:
                    raise
                time.sleep(0.05)
        self.sock.settimeout(timeout)
        self.file = self.sock.makefile('rw')
        self.seq = 0
        self.levels = {}
        self.events = []
        self.capabilities = None

    def close(self):
        self.file.close()
        self.sock.close()

    def on_event(self, msg):
        if msg['event'] == 'gpio_changed':
            self.levels[msg.get('net', msg['pin'])] = msg['level']
        self.events.append(msg)

    def read(self):
        """The next message, or None when QEMU has gone."""
        line = self.file.readline()
        return json.loads(line) if line else None

    def request(self, op, **fields):
        """Send a request and return its answer; None when QEMU has gone."""
        seq = self.seq
        self.seq += 1
        fields.update(v=VERSION, seq=seq, op=op)
        self.file.write(json.dumps(fields) + '\n')
        self.file.flush()
        while True:
            msg = self.read()
            if msg is None:
                return None
            if msg.get('reply_to') != seq:
                self.on_event(msg)
            elif msg['event'] == 'error':
                raise BridgeError(msg)
            else:
                return msg

    def hello(self, time_mode=None):
        fields = {'time_mode': time_mode} if time_mode else {}
        self.capabilities = self.request('hello', **fields)
        for pin in self.capabilities['pins']:
            self.levels[pin.get('net', pin['name'])] = pin['level']
        return self.capabilities

    def read_gpio(self, pin):
        return self.request('read_gpio', pin=pin)['level']

    def drive_gpio(self, pin, level, time_ns=None):
        """level is 0, 1 or None, which lets go of the pin."""
        fields = {} if time_ns is None else {'time_ns': time_ns}
        return self.request('drive_gpio', pin=pin, level=level, **fields)

    def drive_analog(self, pin, millivolts, time_ns=None):
        fields = {} if time_ns is None else {'time_ns': time_ns}
        return self.request('drive_analog', pin=pin, millivolts=millivolts,
                            **fields)

    def advance(self, delta_ns):
        """Deterministic mode: run for delta_ns. Returns the time after."""
        msg = self.request('advance_time', delta_ns=delta_ns)
        return None if msg is None else msg['time_ns']

    def run_until(self, until_ns):
        msg = self.request('run_until', until_ns=until_ns)
        return None if msg is None else msg['time_ns']

    def reset(self):
        return self.request('reset')


def parse_time(text):
    for unit in ('ns', 'us', 'ms', 's'):
        if text.endswith(unit):
            return int(float(text[:-len(unit)]) * UNITS[unit])
    return int(text)


def show(msg):
    if msg['event'] == 'gpio_changed':
        print('%14.6f ms  %-10s %d' % (msg['time_ns'] / 1e6,
                                      msg.get('net', msg['pin']),
                                      msg['level']), flush=True)
    else:
        print('%14.6f ms  %s' % (msg['time_ns'] / 1e6, msg['event']),
              flush=True)


def main():
    parser = argparse.ArgumentParser(
        description='Harness for the e200 software-in-the-loop bridge')
    parser.add_argument('--socket', required=True,
                        help='the Unix socket of the bridge chardev')
    sub = parser.add_subparsers(dest='command', required=True)
    sub.add_parser('pins')
    sub.add_parser('read').add_argument('pin')
    cmd = sub.add_parser('drive')
    cmd.add_argument('pin')
    cmd.add_argument('level', choices=['0', '1', 'z'])
    cmd = sub.add_parser('analog')
    cmd.add_argument('pin')
    cmd.add_argument('millivolts', type=int)
    sub.add_parser('watch').add_argument('--seconds', type=float)
    sub.add_parser('step').add_argument('time', type=parse_time)
    sub.add_parser('realtime')
    sub.add_parser('reset')
    args = parser.parse_args()

    bridge = Bridge(args.socket)
    bridge.on_event = show
    try:
        if args.command == 'pins':
            for pin in bridge.hello()['pins']:
                if 'net' in pin:
                    print('%-6s %-10s %d' % (pin['name'], pin['net'],
                                             pin['level']))
        elif args.command == 'read':
            print(bridge.read_gpio(args.pin))
        elif args.command == 'drive':
            level = None if args.level == 'z' else int(args.level)
            if 'contention' in bridge.drive_gpio(args.pin, level):
                print('the pin is driven to the other level',
                      file=sys.stderr)
        elif args.command == 'analog':
            if 'clipped' in bridge.drive_analog(args.pin, args.millivolts):
                print('outside the range of the converter', file=sys.stderr)
        elif args.command == 'watch':
            bridge.hello()
            end = None
            if args.seconds is not None:
                end = time.monotonic() + args.seconds
            while end is None or time.monotonic() < end:
                left = None if end is None else max(end - time.monotonic(),
                                                    0.001)
                bridge.sock.settimeout(left)
                try:
                    msg = bridge.read()
                except (socket.timeout, TimeoutError):
                    break
                if msg is None:
                    break
                show(msg)
        elif args.command == 'step':
            bridge.hello(time_mode='deterministic')
            now = bridge.advance(args.time)
            if now is not None:
                print('%14.6f ms  stopped' % (now / 1e6))
        elif args.command == 'realtime':
            bridge.hello(time_mode='realtime')
        elif args.command == 'reset':
            bridge.reset()
    except BridgeError as err:
        print('e200_sil.py: ' + str(err), file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
