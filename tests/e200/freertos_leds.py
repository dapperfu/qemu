#!/usr/bin/env python3
#
# Runs the Hello_World_FreeRTOS example for the DEVKIT-MPC5744P, a VLE
# image for the e200z4251n3, on devkit-mpc5744p and watches the RGB LED
# through the harness interface (docs/system/ppc/e200-sil.rst, protocol 2).
# e200 fork only; not for upstream (docs/devel/code-provenance.rst).
#
# The example blinks the three colours in three FreeRTOS tasks: the red
# LED changes every 1000 ms, the green one every 500 ms and the blue one
# every 250 ms, timed by the PIT_0 tick.
#
#   - stepped: with -icount and strict lockstep the firmware is run in
#     steps of 100 ms. Each LED has to change at its period to within
#     50 us, a step has to end at exactly the time asked for, and SAMPLE
#     has to agree with the changes that were reported.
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
from e200_sil import Harness, map_hash    # noqa: E402

MS = 1000000
PERIOD_MS = {'led:D7-red': 1000, 'led:D7-green': 500, 'led:D7-blue': 250}
NETS = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..',
                    'plans', 'devkit-mpc5744p-nets.tsv')
BOOT_HEADER = 0xFA0000
# Stepped: how far from its period a change may be, 50 us
SLACK_NS = 50000


def check(what, ok, detail=''):
    if not ok:
        raise RuntimeError('FAIL %s %s' % (what, detail))
    print('ok   ' + what)


def changes(h):
    """The times of the changes of each LED, in ns."""
    times = {led: [] for led in PERIOD_MS}
    for msg in h.events:
        if msg['type'] == 'OBSERVE' and msg['id'] in times:
            times[msg['id']].append(msg['t'])
    return times


def stepped(h):
    ready = h.hello(mode='lockstep', quantum_ns=100 * MS,
                    map_hash=map_hash(NETS))
    check('icount', ready['timebase']['icount'])
    now = h.sync['t']
    for _ in range(42):
        now += 100 * MS
        got = h.step()['t']
        if got != now:
            check('a step ends at the time asked for', False,
                  '%d, not %d' % (got, now))
        for led in PERIOD_MS:
            if h.sample(led)['led'] != h.values.get(led, 'off'):
                check('SAMPLE agrees with OBSERVE', False, led)
    print('ok   42 steps of 100 ms end on the nanosecond')
    print('ok   SAMPLE agrees with OBSERVE after every step')

    for net, at in changes(h).items():
        # The first change is the task's first run, when the scheduler
        # starts and not on a tick: the periods count from the second
        gaps = sorted({b - a for a, b in zip(at[1:], at[2:])})
        # The tick is exact. Where in the tick a task gets to its LED
        # depends on which other tasks the tick woke up before it.
        check('%s changes every %d ms' % (net, PERIOD_MS[net]),
              len(at) >= 4200 // PERIOD_MS[net] and
              all(abs(g - PERIOD_MS[net] * MS) < SLACK_NS for g in gaps),
              str(gaps))


def realtime(h, seconds):
    h.hello()
    start = time.monotonic()
    first = None
    h.sock.settimeout(seconds + 30)
    while time.monotonic() - start < seconds:
        msg = h.read()
        h.on_event(msg)
        if first is None:
            first = (time.monotonic(), msg['t'])
        last = (time.monotonic(), msg['t'])

    for net, at in changes(h).items():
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
        clock = ['-icount', 'shift=4,sleep=off']
        machine = 'devkit-mpc5744p,sil=sil,sil-strict=on'
    else:
        clock = []
        machine = 'devkit-mpc5744p,sil=sil'

    with tempfile.TemporaryDirectory(prefix='e200-sil-') as tmp:
        path = os.path.join(tmp, 'sil')
        qemu = subprocess.Popen([
            args.qemu, '-M', machine,
            '-display', 'none', '-monitor', 'none', '-serial', 'none',
            '-chardev', 'socket,id=sil,path=%s,server=on,wait=off' % path]
            + clock + load)
        try:
            h = Harness(path)
            if args.mode == 'stepped':
                stepped(h)
            else:
                realtime(h, args.seconds)
        finally:
            qemu.kill()
            qemu.wait()
    return 0


if __name__ == '__main__':
    sys.exit(main())
