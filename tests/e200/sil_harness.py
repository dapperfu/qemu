#!/usr/bin/env python3
#
# Test harness for devkit_sil.elf on the software-in-the-loop bridge of
# devkit-mpc5744p (docs/system/ppc/e200-sil.rst).
# e200 fork only; not for upstream (docs/devel/code-provenance.rst).
#
# It starts QEMU with the firmware, presses the buttons and turns the
# potentiometer through the bridge in deterministic time, and checks that
# the LEDs follow. --trace writes every message of the bridge, without
# the name of the session, so that two runs can be compared: with -icount
# they have to be the same to the nanosecond.
#
# SPDX-License-Identifier: GPL-2.0-or-later

import argparse
import json
import os
import socket
import subprocess
import sys
import tempfile
import time

STEP_NS = 1000000


class Bridge:
    def __init__(self, path):
        self.sock = socket.socket(socket.AF_UNIX)
        for _ in range(100):
            try:
                self.sock.connect(path)
                break
            except OSError:
                time.sleep(0.05)
        else:
            raise RuntimeError('no bridge on ' + path)
        self.sock.settimeout(30)
        self.file = self.sock.makefile('rw')
        self.seq = 0
        self.trace = []
        self.levels = {}
        self.recording = True

    def read(self):
        line = self.file.readline()
        if not line:
            return None
        msg = json.loads(line)
        if msg['event'] == 'error':
            raise RuntimeError('the bridge refused a request: ' + line)
        if msg['event'] == 'gpio_changed':
            self.levels[msg.get('net', msg['pin'])] = msg['level']
        if not self.recording:
            return msg
        logged = dict(msg)
        del logged['session']
        # The capabilities are long, and the same in every run
        for key in ('pins', 'analog'):
            logged.pop(key, None)
        self.trace.append(logged)
        return msg

    def request(self, op, **fields):
        """Send a request and read up to its answer."""
        seq = self.seq
        self.seq += 1
        fields.update(v=1, seq=seq, op=op)
        self.file.write(json.dumps(fields) + '\n')
        self.file.flush()
        while True:
            msg = self.read()
            if msg is None or msg.get('reply_to') == seq:
                return msg

    def step(self):
        return self.request('advance_time', delta_ns=STEP_NS)


def check(what, got, want):
    if got != want:
        raise RuntimeError('%s is %r, expected %r' % (what, got, want))
    print('ok   ' + what)


def run(bridge):
    hello = bridge.request('hello', time_mode='deterministic')
    check('icount', hello['icount'], True)
    for pin in hello['pins']:
        if 'net' in pin:
            bridge.levels[pin['net']] = pin['level']

    # The startup, up to the main loop: both LEDs dark
    bridge.step()
    check('red LED pad after the startup', bridge.levels['led-red'], 1)
    check('green LED pad after the startup', bridge.levels['led-green'], 1)

    bridge.request('drive_gpio', pin='sw1', level=1)
    bridge.step()
    check('red LED pad with SW1 pressed', bridge.levels['led-red'], 0)
    bridge.request('drive_gpio', pin='sw1', level=0)
    bridge.step()
    check('red LED pad with SW1 released', bridge.levels['led-red'], 1)

    bridge.request('drive_analog', pin='potentiometer', millivolts=2500)
    bridge.step()
    check('green LED pad at 2.5 V', bridge.levels['led-green'], 0)
    bridge.request('drive_analog', pin='potentiometer', millivolts=500)
    bridge.step()
    check('green LED pad at 0.5 V', bridge.levels['led-green'], 1)

    # A press that is scheduled inside a step, to the nanosecond
    now = bridge.trace[-1]['time_ns']
    bridge.request('drive_gpio', pin='sw1', level=1,
                   time_ns=now + STEP_NS // 2)
    bridge.step()
    check('red LED pad with SW1 pressed half way', bridge.levels['led-red'],
          0)

    # SW2 ends the firmware, and QEMU with it. The test device asks the
    # main loop to shut down and the CPU runs on until that happens, so
    # how this step ends is not the same in every run: it is not traced.
    bridge.request('drive_gpio', pin='sw2', level=1)
    bridge.recording = False
    bridge.step()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--qemu', required=True)
    parser.add_argument('--cpu', required=True)
    parser.add_argument('--trace')
    parser.add_argument('elf')
    args = parser.parse_args()

    with tempfile.TemporaryDirectory(prefix='e200-sil-') as tmp:
        path = os.path.join(tmp, 'sil')
        qemu = subprocess.Popen([
            args.qemu, '-M', 'devkit-mpc5744p,test-device=on,sil=sil',
            '-cpu', args.cpu, '-display', 'none', '-monitor', 'none',
            '-serial', 'none', '-icount', 'shift=4,sleep=off', '-S',
            '-chardev', 'socket,id=sil,path=%s,server=on,wait=off' % path,
            '-kernel', args.elf])
        try:
            bridge = Bridge(path)
            run(bridge)
            check('QEMU exit status', qemu.wait(timeout=30), 0)
        finally:
            if qemu.poll() is None:
                qemu.kill()
                qemu.wait()
    if args.trace:
        with open(args.trace, 'w') as out:
            for msg in bridge.trace:
                out.write(json.dumps(msg, sort_keys=True) + '\n')
    return 0


if __name__ == '__main__':
    sys.exit(main())
