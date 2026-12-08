#!/usr/bin/env python3
#
# Client, command line harness and stimulus runner for the harness
# interface of the e200 boards (hw/misc/e200_sil.c, protocol version 2,
# docs/system/ppc/e200-sil.rst).
# e200 fork only; not for upstream (docs/devel/code-provenance.rst).
#
#   e200_sil.py --socket PATH info               what the board offers
#   e200_sil.py --socket PATH sample ID          the state of a signal
#   e200_sil.py --socket PATH drive ID VALUE [--mode strong|weak|analog]
#   e200_sil.py --socket PATH fault ID KIND [--mv MV]
#   e200_sil.py --socket PATH watch [--seconds S]
#                                                print what changes on a
#                                                machine that runs
#   e200_sil.py --socket PATH run SCRIPT [--log FILE]
#                                                run a stimulus script in
#                                                lockstep (see below)
#
# IDs are connector pins ("J1-2"), nets ("net:LED_RED"), pads to watch
# ("pad:PC11"), parts ("part:SW1", "part:RV1") and LEDs ("led:D7-red").
# --map-hash checks the board's netlist against the one the harness was
# written for; --nets FILE computes it from plans/devkit-*-nets.tsv.
#
# A stimulus script is JSON: {"quantum_ns": N, "until_ns": T, "steps":
# [{"t": T, "type": "DRIVE"|"FAULT"|"SAMPLE", ...}, ...], "expect":
# [{"t": T, "id": ID, "value": V}, ...]}. Each step goes out at the
# boundary before its time, as a timed request; "expect" checks the value
# a signal has at a time. --log writes every message, both ways, as JSON
# Lines without the session name, so two runs of the same script on the
# same firmware can be compared with cmp.
#
# SPDX-License-Identifier: GPL-2.0-or-later

import argparse
import hashlib
import json
import socket
import sys
import time

VERSION = 2


class HarnessError(Exception):
    """QEMU refused a request."""

    def __init__(self, msg):
        super().__init__('%s: %s' % (msg['code'], msg['message']))
        self.code = msg['code']
        self.msg = msg


def map_hash(nets_tsv):
    """The netlist hash, as plans/tools/devkit_nets.py computes it."""
    with open(nets_tsv, 'rb') as f:
        return hashlib.sha256(f.read()).hexdigest()[:16]


class Harness:
    """A connection to the harness interface on a Unix socket.

    Messages that are not the answer to a request are handed to on_event
    and kept in self.events; self.values has the last value of every
    signal QEMU reported.
    """

    def __init__(self, path, timeout=30, connect_timeout=5, log=None):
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
        self.events = []
        self.values = {}
        self.log = log
        self.ready = None
        self.sync = None

    def close(self):
        self.file.close()
        self.sock.close()

    def _log(self, direction, msg):
        if self.log:
            rec = dict(msg)
            rec.pop('session', None)
            rec['flow'] = direction
            self.log.write(json.dumps(rec, sort_keys=True) + '\n')

    def read(self):
        line = self.file.readline()
        if not line:
            raise EOFError('QEMU closed the harness connection')
        msg = json.loads(line)
        self._log('in', msg)
        if msg['type'] in ('OBSERVE',):
            self.values[msg['id']] = msg['value']
        if msg['type'] == 'EDGE_BATCH':
            for edge in msg['edges']:
                self.values[edge['id']] = edge['value']
        if msg['type'] == 'SYNC':
            self.sync = msg
        return msg

    def on_event(self, msg):
        self.events.append(msg)

    def send(self, type_, **fields):
        seq = self.seq
        self.seq += 1
        fields.update(v=VERSION, seq=seq, type=type_)
        self._log('out', fields)
        self.file.write(json.dumps(fields) + '\n')
        self.file.flush()
        return seq

    def request(self, type_, **fields):
        """Send a request and read up to its answer."""
        seq = self.send(type_, **fields)
        while True:
            msg = self.read()
            if msg.get('ref') == seq:
                if msg['type'] == 'ERROR':
                    raise HarnessError(msg)
                return msg
            self.on_event(msg)

    def hello(self, mode='free', quantum_ns=None, observe=None,
              map_hash=None, board=None, rev=None, soc=None):
        fields = dict(version=VERSION, mode=mode)
        for key, val in (('quantum_ns', quantum_ns), ('observe', observe),
                         ('map_hash', map_hash), ('board', board),
                         ('rev', rev), ('soc', soc)):
            if val is not None:
                fields[key] = val
        self.ready = self.request('HELLO', **fields)
        if mode == 'lockstep':
            self.wait_sync()
        return self.ready

    def wait_sync(self):
        while True:
            msg = self.read()
            if msg['type'] == 'SYNC':
                return msg
            if msg['type'] == 'ERROR':
                raise HarnessError(msg)
            self.on_event(msg)

    def step(self, until=None):
        """Lockstep: run to the next boundary, or to @until."""
        fields = dict(ref=self.sync['seq'])
        if until is not None:
            fields['until'] = until
        self.send('CONTINUE', **fields)
        return self.wait_sync()

    def drive(self, id_, value=None, mode=None, mv=None, t=None):
        fields = dict(id=id_)
        if mode == 'analog':
            fields.update(mode='analog', mv=mv)
        else:
            fields['value'] = value
            if mode:
                fields['mode'] = mode
        if t is not None:
            fields['t'] = t
        return self.request('DRIVE', **fields)

    def fault(self, id_, kind, mv=None, t=None):
        fields = dict(id=id_, fault=kind)
        if mv is not None:
            fields['mv'] = mv
        if t is not None:
            fields['t'] = t
        return self.request('FAULT', **fields)

    def sample(self, id_):
        return self.request('SAMPLE', id=id_)

    def reset(self):
        return self.request('RESET')


def run_script(h, script, map_hash_value):
    """Run a stimulus script in lockstep; return the failed expectations."""
    quantum = script.get('quantum_ns', 1000000)
    h.hello(mode='lockstep', quantum_ns=quantum, map_hash=map_hash_value)
    t0 = h.sync['t']
    steps = sorted(script.get('steps', []), key=lambda s: s['t'])
    expect = sorted(script.get('expect', []), key=lambda e: e['t'])
    until = t0 + script['until_ns']
    failures = []
    while h.sync['t'] < until:
        now = h.sync['t']
        nxt = min(now + quantum, until)
        while steps and t0 + steps[0]['t'] < nxt:
            step = dict(steps.pop(0))
            type_ = step.pop('type')
            step['t'] = max(t0 + step['t'], now)
            if step['t'] == now:
                del step['t']
            h.request(type_, **step)
        while expect and t0 + expect[0]['t'] <= now:
            e = expect.pop(0)
            got = h.sample(e['id'])
            if got['value'] != e['value']:
                failures.append('%s at %d: %s, expected %s' % (
                    e['id'], e['t'], got['value'], e['value']))
        h.step(until=nxt)
    for e in expect:
        got = h.sample(e['id'])
        if got['value'] != e['value']:
            failures.append('%s at %d: %s, expected %s' % (
                e['id'], e['t'], got['value'], e['value']))
    return failures


def main():
    ap = argparse.ArgumentParser(description='Harness for the e200 boards')
    ap.add_argument('--socket', required=True, help='the harness socket')
    ap.add_argument('--map-hash', help='the netlist hash to insist on')
    ap.add_argument('--nets', help='compute the hash from this netlist')
    sub = ap.add_subparsers(dest='cmd', required=True)
    sub.add_parser('info')
    p = sub.add_parser('sample')
    p.add_argument('id')
    p = sub.add_parser('drive')
    p.add_argument('id')
    p.add_argument('value', help='0, 1, z (let go), or millivolts')
    p.add_argument('--mode', choices=('strong', 'weak', 'analog'))
    p = sub.add_parser('fault')
    p.add_argument('id')
    p.add_argument('kind')
    p.add_argument('--mv', type=int)
    p = sub.add_parser('watch')
    p.add_argument('--seconds', type=float, default=5)
    p = sub.add_parser('run')
    p.add_argument('script')
    p.add_argument('--log')
    args = ap.parse_args()

    expected = args.map_hash or (map_hash(args.nets) if args.nets else None)
    log = open(args.log, 'w') if getattr(args, 'log', None) else None
    h = Harness(args.socket, log=log)
    try:
        if args.cmd == 'run':
            with open(args.script) as f:
                failures = run_script(h, json.load(f), expected)
            for f in failures:
                print('FAIL', f)
            print('PASS' if not failures else 'FAIL')
            return 1 if failures else 0
        ready = h.hello(map_hash=expected)
        if args.cmd == 'info':
            print('%s Rev. %s (%s), %s, netlist %s, map hash %s' % (
                ready['board'], ready['rev'], ready['source'], ready['soc'],
                ready['codec'], ready['map_hash']))
            for c in ready['conns']:
                print('  %-8s %-6s %s' % (c['id'], c['role'],
                                          c.get('net', '')))
            for p in ready['parts']:
                print('  %-12s %s on %s' % (p['id'], p['kind'], p['net']))
        elif args.cmd == 'sample':
            print(json.dumps(h.sample(args.id), sort_keys=True))
        elif args.cmd == 'drive':
            if args.mode == 'analog':
                h.drive(args.id, mode='analog', mv=int(args.value))
            elif args.value == 'z':
                h.drive(args.id, None)
            else:
                h.drive(args.id, int(args.value), mode=args.mode)
        elif args.cmd == 'fault':
            h.fault(args.id, args.kind, mv=args.mv)
        elif args.cmd == 'watch':
            end = time.monotonic() + args.seconds
            h.sock.settimeout(0.2)
            while time.monotonic() < end:
                try:
                    msg = h.read()
                except (socket.timeout, TimeoutError):
                    continue
                print(json.dumps(msg, sort_keys=True))
    except HarnessError as e:
        print('error:', e, file=sys.stderr)
        return 1
    finally:
        h.close()
        if log:
            log.close()
    return 0


if __name__ == '__main__':
    sys.exit(main())
