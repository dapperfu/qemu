#!/usr/bin/env python3
#
# Runs the Hello_World_FreeRTOS example for the DEVKIT-MPC5744P, a VLE
# image for the e200z4251n3, on devkit-mpc5744p and watches the RGB LED
# through the software-in-the-loop bridge (docs/system/ppc/e200-sil.rst).
# e200 fork only; not for upstream (docs/devel/code-provenance.rst).
#
# The example blinks the three colours in three FreeRTOS tasks: the red
# LED changes every 1000 ms, the green one every 500 ms and the blue one
# every 250 ms, timed by the PIT_0 tick.
#
#   - stepped: with -icount and the deterministic time mode the firmware
#     is run in steps of 100 ms. Each LED has to change at its period to
#     within 50 us, a step has to end at exactly the time asked for, and
#     read_gpio has to agree with the changes that were reported.
#   - real time: without -icount the firmware runs on its own for a few
#     seconds. The LEDs have to change at their periods within a
#     tolerance, and virtual time has to keep up with the host's.
#
# The image is an ELF file or a raw image of the flash that starts with
# the boot header at 0x00FA0000, as the example's Makefile writes them.
#
# SPDX-License-Identifier: GPL-2.0-or-later

import argparse
import os
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                '..', '..', 'scripts'))
from e200_sil import Bridge    # noqa: E402

MS = 1000000
PERIOD_MS = {'led-red': 1000, 'led-green': 500, 'led-blue': 250}
BOOT_HEADER = 0xFA0000
# Stepped: how far from its period a change may be, 50 us
SLACK_NS = 50000


def check(what, ok, detail=''):
    if not ok:
        raise RuntimeError('FAIL %s %s' % (what, detail))
    print('ok   ' + what)


def changes(bridge):
    """The times of the changes of each LED, in ns."""
    times = {net: [] for net in PERIOD_MS}
    for msg in bridge.events:
        if msg['event'] == 'gpio_changed' and msg.get('net') in times:
            times[msg['net']].append(msg['time_ns'])
    return times


def stepped(bridge):
    hello = bridge.hello(time_mode='deterministic')
    check('icount', hello['icount'])
    now = hello['time_ns']
    for _ in range(42):
        now += 100 * MS
        got = bridge.advance(100 * MS)
        if got != now:
            check('a step ends at the time asked for', False,
                  '%d, not %d' % (got, now))
        for net in PERIOD_MS:
            if bridge.read_gpio(net) != bridge.levels[net]:
                check('read_gpio agrees with gpio_changed', False, net)
    print('ok   42 steps of 100 ms end on the nanosecond')
    print('ok   read_gpio agrees with gpio_changed after every step')

    for net, at in changes(bridge).items():
        # The first change is the task's first run, when the scheduler
        # starts and not on a tick: the periods count from the second
        gaps = sorted({b - a for a, b in zip(at[1:], at[2:])})
        # The tick is exact. Where in the tick a task gets to its LED
        # depends on which other tasks the tick woke up before it.
        check('%s changes every %d ms' % (net, PERIOD_MS[net]),
              len(at) >= 4200 // PERIOD_MS[net] and
              all(abs(g - PERIOD_MS[net] * MS) < SLACK_NS for g in gaps),
              str(gaps))


def realtime(bridge, seconds):
    bridge.hello()
    start = time.monotonic()
    first = None
    bridge.sock.settimeout(seconds + 30)
    while time.monotonic() - start < seconds:
        msg = bridge.read()
        if msg is None:
            break
        bridge.on_event(msg)
        if first is None:
            first = (time.monotonic(), msg['time_ns'])
        last = (time.monotonic(), msg['time_ns'])

    for net, at in changes(bridge).items():
        gaps = [(b - a) / MS for a, b in zip(at, at[1:])]
        want = PERIOD_MS[net]
        check('%s changes about every %d ms' % (net, want),
              len(gaps) >= 2 and all(abs(g - want) < 0.1 * want
                                     for g in gaps),
              str(gaps))
    wall = last[0] - first[0]
    virtual = (last[1] - first[1]) / 1e9
    check('virtual time keeps up with the host',
          abs(virtual - wall) < 0.1 * wall,
          '%.3f s in %.3f s' % (virtual, wall))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--qemu', required=True)
    parser.add_argument('--mode', choices=['stepped', 'realtime'],
                        required=True)
    parser.add_argument('--seconds', type=float, default=4.2)
    parser.add_argument('image')
    args = parser.parse_args()

    with open(args.image, 'rb') as image:
        elf = image.read(4) == b'\x7fELF'
    if elf:
        load = ['-kernel', args.image]
    else:
        load = ['-device', 'loader,file=%s,addr=0x%x,force-raw=on'
                % (args.image, BOOT_HEADER)]
    if args.mode == 'stepped':
        clock = ['-icount', 'shift=4,sleep=off', '-S']
    else:
        clock = []

    with tempfile.TemporaryDirectory(prefix='e200-sil-') as tmp:
        path = os.path.join(tmp, 'sil')
        qemu = subprocess.Popen([
            args.qemu, '-M', 'devkit-mpc5744p,sil=sil',
            '-display', 'none', '-monitor', 'none', '-serial', 'none',
            '-chardev', 'socket,id=sil,path=%s,server=on,wait=off' % path]
            + clock + load)
        try:
            bridge = Bridge(path)
            if args.mode == 'stepped':
                stepped(bridge)
            else:
                realtime(bridge, args.seconds)
        finally:
            qemu.kill()
            qemu.wait()
    return 0


if __name__ == '__main__':
    sys.exit(main())
