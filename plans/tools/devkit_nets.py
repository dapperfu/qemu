#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""
Check a DEVKIT board netlist and write the tables the board model uses.

This file belongs to the e200 fork of QEMU and is not an upstream QEMU
file.

The netlist (plans/devkit-*-nets.tsv) is transcribed from the board's
schematic, one row per connection, with the sheet it is on. This script
checks it against the MCU pin table that plans/tools/mpc57*_pinmux.py
extracted from the reference manual, then writes:

  --c FILE    the C tables of hw/misc/e200_board.h, one board
              description per revision
  --rst FILE  the pin map for the documentation: every connector pin,
              its net, the path to the MCU pad under the default jumper
              positions, and that pad's functions

  plans/tools/devkit_nets.py plans/devkit-mpc5744p-nets.tsv \\
      --pinmux plans/mpc5744p-pinmux.tsv --package lqfp144 \\
      --board DEVKIT-MPC5744P --prefix devkit_mpc5744p \\
      --c hw/ppc/devkit_mpc5744p_nets.c.inc \\
      --rst docs/system/ppc/devkit-mpc5744p-pins.rst.inc

What is checked: every pad exists and is bonded in the package; no pad is
on two nets; every connector has pins 1 to N once each; every net a
connector pin, LED, button, potentiometer, transceiver or link names is
on a pad, a rail or another part; every link names a jumper and one of
its positions; every jumper default is one of its positions.
"""

import argparse
import collections
import hashlib
import re
import sys

PAD_RE = re.compile(r'^P[A-Z]\d{1,2}$')
RECORDS = ('rail', 'pad', 'mcupin', 'conn', 'led', 'button', 'pot',
           'jumper', 'link', 'xcvr', 'uart', 'device')
ROLES = ('signal', 'power', 'gnd', 'nc', 'bus', 'unresolved')


def die(why):
    sys.exit('devkit_nets.py: ' + why)


def attrs(text, where):
    if text in ('', '-'):
        return {}
    out = {}
    for item in text.split(','):
        key, sep, val = item.partition('=')
        if not sep:
            die('%s: attribute "%s" has no value' % (where, item))
        out[key] = val
    return out


def read_nets(path):
    rows, cols = [], None
    with open(path, encoding='utf-8') as f:
        for n, line in enumerate(f, 1):
            line = line.rstrip('\n')
            if not line or line.startswith('#'):
                continue
            cells = line.split('\t')
            if cols is None:
                cols = cells
                continue
            r = dict(zip(cols, cells + [''] * (len(cols) - len(cells))))
            where = '%s:%d' % (path, n)
            if r['record'] not in RECORDS:
                die('%s: unknown record "%s"' % (where, r['record']))
            r['revs'] = r['revs'].split(',')
            r['attrs'] = attrs(r['attrs'], where)
            r['where'] = where
            rows.append(r)
    return rows


def read_pinmux(path, package):
    """{pad: {'mscr': n, 'pin': package pin, 'functions': [...]}}"""
    pads, cols = {}, None
    with open(path, encoding='utf-8') as f:
        for line in f:
            if line.startswith('#'):
                continue
            cells = line.rstrip('\n').split('\t')
            if cols is None:
                cols = cells
                if package not in cols:
                    die('%s has no column %s' % (path, package))
                continue
            r = dict(zip(cols, cells))
            p = pads.setdefault(r['pad'], dict(mscr=int(r['mscr']),
                                               pin=r[package],
                                               functions=[]))
            if r['module'] != 'Reserved' and r['signal'] != '-':
                fn = '%s (%s)' % (r['signal'], r['module'])
                if fn not in p['functions']:
                    p['functions'].append(fn)
    return pads


def jumper_positions(r):
    pos = r['attrs'].get('positions', '').split('|')
    if not pos or r['attrs'].get('default') not in pos:
        die('%s: default not among the positions' % r['where'])
    return pos


def check_rev(rows, rev, pads):
    """The checked description of one revision."""
    mine = [r for r in rows if rev in r['revs']]
    rails = {r['net']: r for r in mine if r['record'] == 'rail'}
    jumpers = {r['part']: r for r in mine if r['record'] == 'jumper'}
    for r in jumpers.values():
        jumper_positions(r)
    pad_of = {}
    for r in mine:
        if r['record'] != 'pad':
            continue
        if r['pad'] not in pads:
            die('%s: no pad %s in the MCU table' % (r['where'], r['pad']))
        if r['net'] in pad_of and pad_of[r['net']] != r['pad']:
            die('%s: net %s on two pads' % (r['where'], r['net']))
        pad_of[r['net']] = r['pad']
    known = set(rails) | set(pad_of)
    for r in mine:
        if r['record'] in ('xcvr', 'uart', 'device', 'mcupin'):
            known.add(r['net'])
        if r['record'] == 'link':
            known.add(r['net'])
            known.add(r['attrs'].get('to', ''))
    # A net named after a pad is that pad's net
    for r in mine:
        for net in (r['net'], r['attrs'].get('to', '')):
            if PAD_RE.match(net or '') and net not in pad_of:
                if net not in pads:
                    die('%s: no pad %s in the MCU table' % (r['where'], net))
                pad_of[net] = net
                known.add(net)
    nets_of_pad = collections.defaultdict(set)
    for net, pad in pad_of.items():
        nets_of_pad[pad].add(net)
        if not pads[pad]['pin'] or pads[pad]['pin'] in ('0', '-'):
            die('rev %s: pad %s is not bonded in this package' % (rev, pad))
    for pad, nets in nets_of_pad.items():
        if len(nets) > 1:
            die('rev %s: pad %s on nets %s' % (rev, pad, sorted(nets)))
    conns = collections.defaultdict(dict)
    for r in mine:
        if r['record'] != 'conn':
            continue
        role = r['attrs'].get('role')
        if role not in ROLES:
            die('%s: role "%s"' % (r['where'], role))
        pin = int(r['pin'])
        if pin in conns[r['part']]:
            die('%s: %s-%d twice' % (r['where'], r['part'], pin))
        if role in ('signal', 'power', 'gnd', 'bus') and r['net'] not in \
                known and role != 'bus':
            die('%s: net %s goes nowhere' % (r['where'], r['net']))
        conns[r['part']][pin] = r
    for part, pins in conns.items():
        if sorted(pins) != list(range(1, max(pins) + 1)):
            die('rev %s: %s has pins %s' % (rev, part, sorted(pins)))
    for r in mine:
        if r['record'] in ('led', 'button', 'pot', 'xcvr', 'uart',
                           'device') and r['net'] not in known:
            die('%s: net %s goes nowhere' % (r['where'], r['net']))
        for key in ('supply', 'hi', 'lo', 'needs'):
            val = r['attrs'].get(key)
            if val and val not in rails:
                die('%s: %s=%s is not a rail' % (r['where'], key, val))
        if r['record'] == 'link':
            j = r['attrs'].get('jumper')
            if j:
                if j not in jumpers:
                    die('%s: no jumper %s' % (r['where'], j))
                if r['attrs'].get('on') not in jumper_positions(jumpers[j]):
                    die('%s: %s has no position %s' % (r['where'], j,
                                                       r['attrs'].get('on')))
    return dict(rows=mine, rails=rails, jumpers=jumpers, pad_of=pad_of,
                conns=conns)


def conducting(desc, link):
    j = link['attrs'].get('jumper')
    if not j:
        return True
    return desc['jumpers'][j]['attrs']['default'] == link['attrs']['on']


def path_to_pad(desc, net):
    """Walk the default-position links from @net to a pad: (pad, path)."""
    seen, todo = {net}, [(net, [])]
    while todo:
        cur, path = todo.pop(0)
        if cur in desc['pad_of']:
            return desc['pad_of'][cur], path
        for r in desc['rows']:
            if r['record'] != 'link' or not conducting(desc, r):
                continue
            a, b = r['net'], r['attrs']['to']
            for x, y in ((a, b), (b, a)):
                if x == cur and y not in seen:
                    seen.add(y)
                    todo.append((y, path + [r['part']]))
    return None, None


def c_str(text):
    return '"%s"' % text.replace('\\', '\\\\').replace('"', '\\"')


BUS = {'can': 'E200_BOARD_BUS_CAN', 'lin': 'E200_BOARD_BUS_LIN',
       'flexray': 'E200_BOARD_BUS_FLEXRAY'}
ROLE = {'signal': 'E200_BOARD_CONN_SIGNAL', 'power': 'E200_BOARD_CONN_POWER',
        'gnd': 'E200_BOARD_CONN_GND', 'nc': 'E200_BOARD_CONN_NC',
        'bus': 'E200_BOARD_CONN_BUS',
        'unresolved': 'E200_BOARD_CONN_UNRESOLVED'}
KIND = {'ltrans': 'E200_BOARD_LINK_LTRANS', 'jumper': 'E200_BOARD_LINK_JUMPER',
        'resistor': 'E200_BOARD_LINK_RESISTOR'}


def c_rev(desc, args, rev, pads):
    name = '%s_rev_%s' % (args.prefix, rev.lower())
    nets = []

    def net(n):
        if n not in nets:
            nets.append(n)
        return nets.index(n)

    for n in sorted(desc['rails']):
        net(n)
    for r in desc['rows']:
        if r['net'] not in ('', '-'):
            net(r['net'])
        if r['record'] == 'link':
            net(r['attrs']['to'])
    jumpers = sorted(desc['jumpers'])
    out = []

    def table(ctype, suffix, record, fmt):
        rows = [r for r in desc['rows'] if r['record'] == record]
        out.append('')
        out.append('static const %s %s_%s[] = {' % (ctype, name, suffix))
        for r in rows:
            out.append('    ' + fmt(r) + ',')
        if not rows:
            out.append('    { 0 },')
        out.append('};')
        return len(rows)

    counts = {}
    counts['conns'] = table(
        'E200BoardConn', 'conns', 'conn',
        lambda r: '{ %s, %d, %s }' % (
            c_str(r['name']), net(r['net']) if r['net'] not in ('', '-')
            else -1, ROLE[r['attrs']['role']]))
    counts['leds'] = table(
        'E200BoardLed', 'leds', 'led',
        lambda r: '{ %s, %d, %s, %d, %s, %s }' % (
            c_str(r['name']), net(r['net']),
            'true' if r['attrs']['active'] == 'low' else 'false',
            net(r['attrs']['supply']), r['attrs'].get('r', '0'),
            c_str(r['attrs'].get('color', 'unknown'))))
    counts['buttons'] = table(
        'E200BoardButton', 'buttons', 'button',
        lambda r: '{ %s, %d, %s, %d, %s, %s }' % (
            c_str(r['name']), net(r['net']),
            'true' if r['attrs']['active'] == 'high' else 'false',
            net(r['attrs']['supply']),
            'true' if r['attrs'].get('pull') == 'down' else 'false',
            r['attrs'].get('pull_r', '0')))
    counts['pots'] = table(
        'E200BoardPot', 'pots', 'pot',
        lambda r: '{ %s, %d, %d, %d, %s }' % (
            c_str(r['name']), net(r['net']), net(r['attrs']['hi']),
            net(r['attrs']['lo']), r['attrs'].get('r', '0')))
    counts['jumpers'] = len(jumpers)
    out.append('')
    out.append('static const E200BoardJumper %s_jumpers[] = {' % name)
    for j in jumpers:
        a = desc['jumpers'][j]['attrs']
        out.append('    { %s, %s, %s },' % (c_str(j), c_str(a['positions']),
                                            c_str(a['default'])))
    if not jumpers:
        out.append('    { 0 },')
    out.append('};')
    counts['links'] = table(
        'E200BoardLink', 'links', 'link',
        lambda r: '{ %s, %d, %d, %s, %d, %s }' % (
            c_str(r['name']), net(r['net']), net(r['attrs']['to']),
            KIND[r['attrs']['kind']],
            jumpers.index(r['attrs']['jumper'])
            if r['attrs'].get('jumper') else -1,
            c_str(r['attrs'].get('on', ''))))
    counts['xcvrs'] = table(
        'E200BoardXcvr', 'xcvrs', 'xcvr',
        lambda r: '{ %s, %d, %s, %s, %d, %s }' % (
            c_str(r['name']), net(r['net']), BUS[r['attrs']['bus']],
            c_str(r['pin']), net(r['attrs']['needs']),
            c_str(r['attrs'].get('chip', ''))))
    counts['uarts'] = table(
        'E200BoardUart', 'uarts', 'uart',
        lambda r: '{ %s, %d, %s }' % (
            c_str(r['name']), net(r['net']),
            'true' if r['attrs'].get('dir') == 'to_host' else 'false'))
    # The nets go first, but are written last: the tables add to them
    head = ['static const E200BoardNet %s_nets[] = {' % name]
    for n in nets:
        pad = desc['pad_of'].get(n)
        rail = desc['rails'].get(n)
        head.append('    { %s, %d, %s },' % (
            c_str(n), pads[pad]['mscr'] if pad else -1,
            rail['attrs']['mv'] if rail else '-1'))
    head.append('};')
    out = head + out
    out.append('')
    out.append('static const E200BoardDesc %s = {' % name)
    out.append('    .board = %s,' % c_str(args.board))
    out.append('    .rev = %s,' % c_str(rev))
    out.append('    .source = %s,' % c_str(args.source.get(rev, '')))
    out.append('    .nets = %s_nets,' % name)
    out.append('    .num_nets = %d,' % len(nets))
    for key in ('conns', 'leds', 'buttons', 'pots', 'jumpers', 'links',
                'xcvrs', 'uarts'):
        out.append('    .%s = %s_%s,' % (key, name, key))
        out.append('    .num_%s = %d,' % (key, counts[key]))
    out.append('};')
    return out


def rst(descs, args, pads):
    out = ['.. SPDX-License-' 'Identifier: GPL-2.0-or-later', '',
           '.. This file is generated by plans/tools/devkit_nets.py from',
           '   %s; do not edit.' % args.nets, '']
    for rev, desc in descs:
        title = '%s Rev. %s connector pins' % (args.board, rev)
        out += [title, '^' * len(title), '',
                'Source: %s. The path is the one the default jumper '
                'positions make.' % args.source.get(rev, ''), '',
                '.. list-table::', '   :header-rows: 1', '',
                '   * - Pin', '     - Net', '     - Path', '     - Pad',
                '     - Pad functions']
        for part in sorted(desc['conns'], key=lambda p: (p[0], int(p[1:])
                                                        if p[1:].isdigit()
                                                        else 0)):
            for pin in sorted(desc['conns'][part]):
                r = desc['conns'][part][pin]
                role = r['attrs']['role']
                pad, path = (None, None)
                if role == 'signal':
                    pad, path = path_to_pad(desc, r['net'])
                if role != 'signal':
                    via, padtxt, fns = role, '-', '-'
                elif pad is None:
                    via, padtxt, fns = 'no pad with the default jumpers', \
                        '-', '-'
                else:
                    via = ' '.join(path) if path else 'direct'
                    padtxt = '%s (pin %s)' % (pad, pads[pad]['pin'])
                    fns = ', '.join(pads[pad]['functions'])
                out += ['   * - %s-%d' % (part, pin),
                        '     - %s' % (r['net'] if r['net'] not in
                                       ('', '-') else '-'),
                        '     - %s' % via, '     - %s' % padtxt,
                        '     - %s' % fns]
        out.append('')
    return '\n'.join(out) + '\n'


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('nets', help='the board netlist TSV')
    ap.add_argument('--pinmux', required=True, help='the MCU pin table TSV')
    ap.add_argument('--package', required=True,
                    help='the pin column of the board package')
    ap.add_argument('--board', required=True, help='board name for output')
    ap.add_argument('--prefix', required=True, help='C name prefix')
    ap.add_argument('--source', action='append', default=[],
                    metavar='REV=TEXT', help='schematic of a revision')
    ap.add_argument('--c', help='write the C board descriptions here')
    ap.add_argument('--rst', help='write the pin map here')
    args = ap.parse_args()
    args.source = dict(s.split('=', 1) for s in args.source)

    rows = read_nets(args.nets)
    pads = read_pinmux(args.pinmux, args.package)
    revs = sorted({rev for r in rows for rev in r['revs']})
    descs = [(rev, check_rev(rows, rev, pads)) for rev in revs]
    with open(args.nets, 'rb') as f:
        digest = hashlib.sha256(f.read()).hexdigest()[:16]
    if args.c:
        out = ['/*',
               ' * %s board nets (e200 fork; not an upstream QEMU file)'
               % args.board,
               ' *',
               ' * Generated by plans/tools/devkit_nets.py from',
               ' * %s; do not edit.' % args.nets,
               ' *',
               ' * SPDX-License-' 'Identifier: GPL-2.0-or-later',
               ' */', '',
               '#define %s_NETS_HASH "%s"' % (args.prefix.upper(), digest)]
        for rev, desc in descs:
            out.append('')
            out += c_rev(desc, args, rev, pads)
        with open(args.c, 'w', encoding='utf-8') as f:
            f.write('\n'.join(out) + '\n')
    if args.rst:
        with open(args.rst, 'w', encoding='utf-8') as f:
            f.write(rst(descs, args, pads))
    for rev, desc in descs:
        signal = [r for p in desc['conns'].values() for r in p.values()
                  if r['attrs']['role'] == 'signal']
        to_pad = sum(1 for r in signal if path_to_pad(desc, r['net'])[0])
        print('%s rev %s: %d connector pins, %d signal, %d reach a pad with '
              'the default jumpers; %d pads on nets; hash %s' % (
                  args.board, rev, sum(len(p) for p in desc['conns'].values()),
                  len(signal), to_pad, len(desc['pad_of']), digest))


if __name__ == '__main__':
    main()
