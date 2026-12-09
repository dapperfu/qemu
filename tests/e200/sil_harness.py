#!/usr/bin/env python3
#
# End-to-end test of a firmware on the harness interface of a DEVKIT
# machine (docs/system/ppc/e200-sil.rst, protocol version 2).
# e200 fork only; not for upstream (docs/devel/code-provenance.rst).
#
# It starts QEMU in strict lockstep mode with the firmware, checks the
# netlist hash, presses the board's buttons, turns its potentiometer,
# drives a header pin and checks that the firmware answers on the LEDs
# and on another header pin, at the virtual times the protocol reports.
# Two answers come from interrupts: SW1's rising edge is a SIUL2
# external interrupt whose handler toggles an LED, and a PIT channel
# toggles a header pin at a fixed period (devkit_sil.c).
# --log writes every message both ways, without the session name, so
# that two runs can be compared: with -icount they have to be the same to
# the nanosecond.
#
# SPDX-License-Identifier: GPL-2.0-or-later

import argparse
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                '..', '..', 'scripts'))
from e200_sil import Harness, map_hash  # noqa: E402

STEP_NS = 1000000
SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..')

# What each board has where (plans/devkit-*-nets.tsv)
PROFILES = {
    'devkit-mpc5744p': dict(
        nets='plans/devkit-mpc5744p-nets.tsv', red='led:D7-red',
        green='led:D7-green', blue='led:D7-blue', sw1='part:SW1',
        sw2='part:SW2', pot='part:RV1', out='J1-2', inp='J1-4',
        heartbeat='J1-6', heartbeat_ns=250000),
    'devkit-mpc5748g': dict(
        nets='plans/devkit-mpc5748g-nets.tsv', red='led:DS4',
        green='led:DS5', blue=None, sw1='part:SW4', sw2='part:SW2',
        pot=None, out='J3-2', inp='J3-4', heartbeat=None),
}


def check(what, got, want):
    if got != want:
        raise RuntimeError('%s is %r, expected %r' % (what, got, want))
    print('ok   ' + what)


def led(h, id_):
    return h.sample(id_)['led']


def observed(h, id_, since):
    """The OBSERVEs of id_ from virtual time since on."""
    return [e for e in h.events if e['type'] == 'OBSERVE' and
            e['id'] == id_ and e['t'] >= since]


def press_sw1(h, p, presses):
    """Press and release SW1; the blue LED toggles on the press."""
    t = h.sync['t']
    h.drive(p['sw1'], 1)
    h.step()
    check('red LED with SW1 pressed', led(h, p['red']), 'on')
    if p['blue']:
        want = 'on' if presses % 2 else 'off'
        check('blue LED after press %d of SW1' % presses, led(h, p['blue']),
              want)
        # The interrupt handler, not the main loop, drove it
        changes = observed(h, p['blue'], t)
        check('blue LED changes for press %d' % presses,
              [(e['value'], e['cause']) for e in changes], [(want, 'mcu')])
    h.drive(p['sw1'], 0)
    h.step()
    check('red LED with SW1 released', led(h, p['red']), 'off')
    if p['blue']:
        check('blue LED kept on the release (rising edge only)',
              led(h, p['blue']), want)


def run(h, p, log):
    ready = h.hello(mode='lockstep', quantum_ns=STEP_NS,
                    map_hash=map_hash(os.path.join(SRC, p['nets'])))
    check('icount', ready['timebase']['icount'], True)
    check('strict', ready['strict'], True)

    # The startup, up to the main loop: both LEDs dark
    h.step()
    check('red LED after the startup', led(h, p['red']), 'off')
    check('green LED after the startup', led(h, p['green']), 'off')
    check('header output after the startup', h.sample(p['out'])['value'],
          'low')

    if p['blue']:
        check('blue LED after the startup', led(h, p['blue']), 'off')
    press_sw1(h, p, 1)
    press_sw1(h, p, 2)

    if p['pot']:
        h.drive(p['pot'], 3200)
        h.step()
        check('green LED above half travel', led(h, p['green']), 'on')
        h.drive(p['pot'], 600)
        h.step()
        check('green LED below half travel', led(h, p['green']), 'off')

    # The header input to the header output, through the firmware
    h.drive(p['inp'], 1)
    h.step()
    check('header output with the input high', h.sample(p['out'])['value'],
          'high')
    # A level scheduled inside a step, to the nanosecond
    t = h.sync['t'] + STEP_NS // 2
    h.drive(p['inp'], 0, t=t)
    h.step()
    check('header output with the input low', h.sample(p['out'])['value'],
          'low')
    changes = [e for e in h.events if e['type'] == 'OBSERVE' and
               e['id'] == 'net:' + h.sample(p['inp'])['net'] and
               e['value'] == 'low']
    check('input change at its time', changes[-1]['t'], t)

    if p['heartbeat']:
        check_heartbeat(h, p)

    # SW2 ends the firmware, and QEMU with it. The test device asks the
    # main loop to shut down and the CPU runs on until that happens, so
    # how this step ends is not the same in every run: it is not logged.
    h.drive(p['sw2'], 1)
    h.log = None
    if log:
        log.flush()
    h.send('CONTINUE', ref=h.sync['seq'])


def check_heartbeat(h, p):
    """The PIT toggles the heartbeat pin at its period, in virtual time."""
    net = 'net:' + h.sample(p['heartbeat'])['net']
    changes = observed(h, net, 0)
    # The first change is the firmware turning the output on, low; the
    # PIT handler's toggles follow, high first
    while changes and changes[0]['value'] != 'high':
        changes.pop(0)
    edges = [e['t'] for e in changes]
    period = p['heartbeat_ns']
    want = (h.sync['t'] - edges[0]) // period + 1
    check('heartbeat toggles', len(edges), want)
    # Under -icount the timer expires on the nanosecond and the handler
    # takes the same path each time, so every gap is the period exactly
    check('heartbeat gaps (ns)',
          sorted(set(b - a for a, b in zip(edges, edges[1:]))), [period])
    check('heartbeat driven by the MCU',
          sorted(set(e['cause'] for e in changes)), ['mcu'])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--qemu', required=True)
    parser.add_argument('--machine', default='devkit-mpc5744p')
    parser.add_argument('--cpu')
    parser.add_argument('--log')
    parser.add_argument('elf')
    args = parser.parse_args()
    p = PROFILES[args.machine]

    log = open(args.log, 'w') if args.log else None
    with tempfile.TemporaryDirectory(prefix='e200-sil-') as tmp:
        path = os.path.join(tmp, 'sil')
        cmd = [args.qemu, '-M', '%s,test-device=on,sil=sil,sil-strict=on' %
               args.machine, '-display', 'none', '-monitor', 'none',
               '-serial', 'none', '-icount', 'shift=4,sleep=off',
               '-chardev', 'socket,id=sil,path=%s,server=on,wait=off' % path,
               '-kernel', args.elf]
        if args.cpu:
            cmd[1:1] = ['-cpu', args.cpu]
        qemu = subprocess.Popen(cmd)
        try:
            h = Harness(path, log=log)
            run(h, p, log)
            check('QEMU exit status', qemu.wait(timeout=30), 0)
        finally:
            if qemu.poll() is None:
                qemu.kill()
                qemu.wait()
            if log:
                log.close()
    return 0


if __name__ == '__main__':
    sys.exit(main())
