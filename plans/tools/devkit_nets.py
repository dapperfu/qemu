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
      --source "E1=SCH-29333 Rev. E1 (23 May 2019)" \\
      --c hw/ppc/devkit_mpc5744p_nets.c.inc \\
      --rst docs/system/ppc/devkit-mpc5744p-pins.rst.inc

  plans/tools/devkit_nets.py plans/devkit-mpc5748g-nets.tsv \\
      --pinmux plans/mpc5748g-pinmux.tsv --package lqfp176 \\
      --board DEVKIT-MPC5748G --prefix devkit_mpc5748g \\
      --c hw/ppc/devkit_mpc5748g_nets.c.inc

The output depends on the two TSV files and the arguments only, so the
same inputs always give the same bytes. With --check the files named by
--c and --rst are compared with what would be written instead of being
written; any difference, including a stale netlist hash, is an error.

The schematic of a revision comes from its "revision" row, or from
--source REV=TEXT for a netlist without one.

What is checked, for each revision:
  - records, attributes and their values: an element or attribute the
    board model cannot represent is an error, not a silent omission;
  - duplicate IDs: a name used twice by the same kind of record, the
    same pad listed twice, a connector pin twice;
  - pads: every pad exists in the MCU table and is bonded in the
    package; no pad is on two nets, no net on two pads;
  - connectors: the name is <part>-<pin>, pins are 1 to N once each;
  - conflicting aliases: one part terminal (part:<part>:<pin>) on two
    nets, or a net whose name is a pad but which is on another pad;
  - missing terminals: a part, pin or required attribute left out;
  - routes: links name a jumper and one of its positions, every jumper
    default is one of its positions, a link does not join a net to
    itself, two pads, or two rails at different voltages; with the
    default jumpers no net reaches two pads or two rails at different
    voltages;
  - orphans: a net that only one link names and nothing else uses, a
    jumper that no link, part or rail (source=) refers to;
  - every net a connector pin, LED, button, potentiometer, transceiver
    or link names is on a pad, a rail or another part.
"""

import argparse
import collections
import hashlib
import re
import sys

PAD_RE = re.compile(r'^P[A-Z]\d{1,2}$')
PART_RE = re.compile(r'^[A-Z][A-Z0-9_]*$')
RECORDS = ('rail', 'pad', 'mcupin', 'conn', 'led', 'button', 'pot',
           'jumper', 'link', 'xcvr', 'uart', 'device', 'revision')
ROLES = ('signal', 'power', 'gnd', 'nc', 'bus', 'unresolved')
DEVICE_ROLES = ('test_point', 'sd_card', 'crystal', 'termination',
                'reset_button', 'sbc_spi', 'sbc_analog_out',
                'sbc_fccu_monitor')

# The attributes each record takes: {name: (required, check)}
INT = re.compile(r'^\d+$')


def one_of(*values):
    return lambda v: v in values


def is_int(v):
    return bool(INT.match(v))


def anything(v):
    return v != ''


ATTRS = {
    'rail': {'mv': (True, is_int), 'source': (False, anything)},
    'pad': {},
    'mcupin': {},
    'conn': {'role': (True, one_of(*ROLES))},
    'led': {'active': (True, one_of('low', 'high')),
            'supply': (True, anything), 'r': (False, is_int),
            'color': (False, anything)},
    'button': {'active': (True, one_of('low', 'high')),
               'supply': (True, anything),
               'pull': (False, one_of('up', 'down')),
               'pull_r': (False, is_int)},
    'pot': {'hi': (True, anything), 'lo': (True, anything),
            'r': (False, is_int)},
    'jumper': {'positions': (True, anything), 'default': (True, anything)},
    'link': {'to': (True, anything),
             'kind': (True, one_of('ltrans', 'jumper', 'resistor')),
             'jumper': (False, anything), 'on': (False, anything),
             'chip': (False, anything), 'dir': (False, anything),
             'vccb': (False, anything)},
    'xcvr': {'bus': (True, one_of('can', 'lin', 'flexray')),
             'needs': (True, anything), 'chip': (False, anything)},
    'uart': {'dir': (True, one_of('to_host', 'to_mcu'))},
    'device': {'role': (True, one_of(*DEVICE_ROLES)),
               'via': (False, anything), 'hz': (False, is_int),
               'r': (False, is_int), 'to': (False, anything),
               'jumper': (False, anything), 'on': (False, anything)},
    'revision': {'date': (True, anything)},
}

# Records that name a part terminal, and the columns they must fill
TERMINALS = {
    'conn': ('part', 'pin'), 'led': ('part', 'pin'),
    'button': ('part', 'pin'), 'pot': ('part', 'pin'),
    'xcvr': ('part', 'pin'), 'uart': ('part', 'pin'),
    'device': ('part', 'pin'), 'mcupin': ('part', 'pin'),
    'link': ('part',), 'jumper': ('part',),
}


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
        if key in out:
            die('%s: attribute %s twice' % (where, key))
        out[key] = val
    return out


def check_attrs(r):
    allowed = ATTRS[r['record']]
    for key, val in r['attrs'].items():
        if key not in allowed:
            die('%s: %s has no attribute "%s" the board model can '
                'represent' % (r['where'], r['record'], key))
        if not allowed[key][1](val):
            die('%s: %s=%s is not supported' % (r['where'], key, val))
    for key, (required, _) in allowed.items():
        if required and key not in r['attrs']:
            die('%s: %s needs %s=' % (r['where'], r['record'], key))


def check_terminal(r):
    for col in TERMINALS.get(r['record'], ()):
        if r[col] in ('', '-'):
            die('%s: %s %s has no %s' % (r['where'], r['record'],
                                          r['name'], col))
    if r['record'] in TERMINALS and not PART_RE.match(r['part']):
        die('%s: "%s" is not a part designator' % (r['where'], r['part']))
    if r['record'] == 'conn':
        if not INT.match(r['pin']) or int(r['pin']) < 1:
            die('%s: connector pin "%s"' % (r['where'], r['pin']))
        if r['name'] != '%s-%s' % (r['part'], r['pin']):
            die('%s: connector pin %s-%s is named %s' % (
                r['where'], r['part'], r['pin'], r['name']))
    if r['record'] == 'jumper' and r['name'] != r['part']:
        die('%s: jumper %s on part %s' % (r['where'], r['name'],
                                          r['part']))
    if r['record'] == 'pad' and r['pad'] in ('', '-'):
        die('%s: pad row without a pad' % r['where'])
    if r['record'] not in ('pad', 'revision', 'jumper') and \
            r['net'] in ('', '-') and \
            not (r['record'] == 'conn' and
                 r['attrs'].get('role') in ('nc', 'unresolved')):
        die('%s: %s %s is on no net' % (r['where'], r['record'],
                                         r['name']))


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
            if len(cells) > len(cols):
                die('%s:%d: %d columns, the header has %d' % (
                    path, n, len(cells), len(cols)))
            r = dict(zip(cols, cells + [''] * (len(cols) - len(cells))))
            where = '%s:%d' % (path, n)
            if r['record'] not in RECORDS:
                die('%s: unknown record "%s"' % (where, r['record']))
            r['revs'] = r['revs'].split(',')
            if '' in r['revs'] or len(set(r['revs'])) != len(r['revs']):
                die('%s: revisions "%s"' % (where, ','.join(r['revs'])))
            r['attrs'] = attrs(r['attrs'], where)
            r['where'] = where
            check_attrs(r)
            check_terminal(r)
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
    if '' in pos or len(set(pos)) != len(pos):
        die('%s: positions "%s"' % (r['where'],
                                    r['attrs'].get('positions')))
    if r['attrs'].get('default') not in pos:
        die('%s: default not among the positions' % r['where'])
    return pos


def check_ids(mine, rev):
    """Duplicate IDs and conflicting aliases of one revision."""
    seen = {}
    for r in mine:
        if r['record'] == 'pad':
            key = ('pad', r['pad'], r['net'])
        else:
            key = (r['record'], r['name'])
        if key in seen:
            die('%s: %s %s already at %s' % (r['where'], key[0], key[1],
                                             seen[key]))
        seen[key] = r['where']
    # One part terminal is one node: part:<part>:<pin>
    term = {}
    for r in mine:
        if r['record'] not in ('conn', 'led', 'button', 'pot', 'xcvr',
                               'uart', 'device', 'mcupin', 'link'):
            continue
        if r['pin'] in ('', '-') or r['net'] in ('', '-'):
            continue
        key = (r['part'], r['pin'])
        if key in term and term[key][0] != r['net']:
            die('rev %s: %s: part:%s:%s is %s here and %s at %s' % (
                rev, r['where'], r['part'], r['pin'], r['net'],
                term[key][0], term[key][1]))
        term[key] = (r['net'], r['where'])


def link_ends(r):
    return r['net'], r['attrs']['to']


def check_rev(rows, rev, pads):
    """The checked description of one revision."""
    mine = [r for r in rows if rev in r['revs']]
    check_ids(mine, rev)
    rails = {r['net']: r for r in mine if r['record'] == 'rail'}
    for net, r in rails.items():
        if r['name'] != net:
            die('%s: rail %s on net %s' % (r['where'], r['name'], net))
    jumpers = {r['part']: r for r in mine if r['record'] == 'jumper'}
    for r in jumpers.values():
        jumper_positions(r)
    pad_of = {}
    for r in mine:
        if r['record'] != 'pad':
            continue
        if r['pad'] not in pads:
            die('%s: no pad %s in the MCU table' % (r['where'], r['pad']))
        if PAD_RE.match(r['net']) and r['net'] != r['pad']:
            die('%s: net %s is named after another pad than %s' % (
                r['where'], r['net'], r['pad']))
        if r['net'] in rails:
            die('%s: pad %s on rail %s' % (r['where'], r['pad'], r['net']))
        if r['net'] in pad_of and pad_of[r['net']] != r['pad']:
            die('%s: net %s on two pads' % (r['where'], r['net']))
        pad_of[r['net']] = r['pad']
    known = set(rails) | set(pad_of)
    for r in mine:
        if r['record'] in ('xcvr', 'uart', 'device', 'mcupin'):
            known.add(r['net'])
        if r['record'] == 'conn' and r['attrs']['role'] == 'bus':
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
        pin = int(r['pin'])
        if pin in conns[r['part']]:
            die('%s: %s-%d twice' % (r['where'], r['part'], pin))
        if role in ('signal', 'power', 'gnd') and r['net'] not in known:
            die('%s: net %s goes nowhere' % (r['where'], r['net']))
        if role in ('power', 'gnd') and r['net'] not in rails:
            die('%s: %s pin on %s, which is not a rail' % (
                r['where'], role, r['net']))
        if role == 'nc' and r['net'] in known:
            die('%s: unconnected pin on net %s, which goes somewhere' % (
                r['where'], r['net']))
        conns[r['part']][pin] = r
    for part, pins in conns.items():
        if sorted(pins) != list(range(1, max(pins) + 1)):
            die('rev %s: %s has pins %s' % (rev, part, sorted(pins)))
    used_jumpers = set()
    for r in mine:
        if r['record'] in ('led', 'button', 'pot', 'xcvr', 'uart',
                           'device') and r['net'] not in known:
            die('%s: net %s goes nowhere' % (r['where'], r['net']))
        for key in ('supply', 'hi', 'lo', 'needs'):
            val = r['attrs'].get(key)
            if val and val not in rails:
                die('%s: %s=%s is not a rail' % (r['where'], key, val))
        if r['record'] in ('link', 'device'):
            j = r['attrs'].get('jumper')
            if j:
                if j not in jumpers:
                    die('%s: no jumper %s' % (r['where'], j))
                if r['attrs'].get('on') not in jumper_positions(jumpers[j]):
                    die('%s: %s has no position %s' % (r['where'], j,
                                                       r['attrs'].get('on')))
                used_jumpers.add(j)
            elif 'on' in r['attrs']:
                die('%s: on= without jumper=' % r['where'])
        for key in ('vccb', 'source'):
            v = r['attrs'].get(key)
            if v and r['record'] in ('link', 'rail'):
                if v not in jumpers:
                    die('%s: %s=%s is not a jumper' % (r['where'], key, v))
                used_jumpers.add(v)
        if r['record'] == 'device' and r['attrs'].get('to') and \
                r['attrs']['to'] not in known:
            die('%s: net %s goes nowhere' % (r['where'], r['attrs']['to']))
    for j, r in jumpers.items():
        if j not in used_jumpers:
            die('%s: jumper %s changes nothing: no link or part names it'
                % (r['where'], j))
    check_routes(mine, rev, rails, pad_of)
    return dict(rows=mine, rails=rails, jumpers=jumpers, pad_of=pad_of,
                conns=conns)


def check_routes(mine, rev, rails, pad_of):
    """Links, orphan nets, and what the default jumpers connect."""
    links = [r for r in mine if r['record'] == 'link']
    uses = collections.Counter()
    for r in mine:
        if r['record'] != 'link' and r['net'] not in ('', '-'):
            uses[r['net']] += 1
        if r['record'] == 'device' and r['attrs'].get('to'):
            uses[r['attrs']['to']] += 1
    for r in links:
        a, b = link_ends(r)
        if a == b:
            die('%s: link %s joins %s to itself' % (r['where'], r['name'],
                                                    a))
        if a in rails and b in rails:
            mv = {int(rails[n]['attrs']['mv']) for n in (a, b)} - {0}
            if len(mv) > 1:
                die('%s: link %s joins rails %s and %s at %s mV' % (
                    r['where'], r['name'], a, b, sorted(mv)))
        if a in pad_of and b in pad_of:
            die('%s: link %s joins pads %s and %s' % (
                r['where'], r['name'], pad_of[a], pad_of[b]))
        if r['attrs']['kind'] == 'jumper' and 'jumper' not in r['attrs']:
            die('%s: jumper link %s names no jumper' % (r['where'],
                                                       r['name']))
    for r in links:
        for net in link_ends(r):
            if net in rails or net in pad_of or uses[net]:
                continue
            others = [x for x in links if x is not r and net in link_ends(x)]
            if not others:
                die('%s: net %s is an orphan: only link %s names it' % (
                    r['where'], net, r['name']))
    # The default jumper positions: union-find over the conducting links
    parent = {}

    def find(x):
        parent.setdefault(x, x)
        while parent[x] != x:
            parent[x] = parent[parent[x]]
            x = parent[x]
        return x

    desc = dict(jumpers={r['part']: r for r in mine
                         if r['record'] == 'jumper'})
    for r in links:
        if conducting(desc, r):
            a, b = link_ends(r)
            parent[find(a)] = find(b)
    groups = collections.defaultdict(set)
    for net in parent:
        groups[find(net)].add(net)
    for nets in groups.values():
        on_pads = sorted({pad_of[n] for n in nets if n in pad_of})
        if len(on_pads) > 1:
            die('rev %s: the default jumpers join pads %s (nets %s)' % (
                rev, on_pads, sorted(nets)))
        mv = {int(rails[n]['attrs']['mv']) for n in nets if n in rails}
        if len(mv - {0}) > 1:
            die('rev %s: the default jumpers join rails at %s mV (nets %s)'
                % (rev, sorted(mv), sorted(nets)))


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
        if r['record'] == 'revision':
            continue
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


def c_file(descs, args, pads, digest):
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
    return '\n'.join(out) + '\n'


def sources(rows, args):
    """The schematic of each revision: its revision row, else --source."""
    out = dict(args.source)
    seen = {}
    for r in rows:
        if r['record'] != 'revision':
            continue
        for rev in r['revs']:
            if rev in seen:
                die('%s: revision %s already at %s' % (r['where'], rev,
                                                       seen[rev]))
            seen[rev] = r['where']
            text = '%s Rev. %s (%s)' % (r['name'], rev, r['attrs']['date'])
            if rev in args.source and args.source[rev] != text:
                die('%s: --source %s=%s, the netlist says %s' % (
                    r['where'], rev, args.source[rev], text))
            out[rev] = text
    return out


def emit(path, text, check):
    if not check:
        with open(path, 'w', encoding='utf-8') as f:
            f.write(text)
        return True
    try:
        with open(path, encoding='utf-8') as f:
            old = f.read()
    except OSError as e:
        print('devkit_nets.py: %s: %s' % (path, e.strerror),
              file=sys.stderr)
        return False
    if old != text:
        print('devkit_nets.py: %s is not what %s generates' % (path,
                                                              sys.argv[1]),
              file=sys.stderr)
        return False
    return True


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('nets', help='the board netlist TSV')
    ap.add_argument('--pinmux', required=True, help='the MCU pin table TSV')
    ap.add_argument('--package', required=True,
                    help='the pin column of the board package')
    ap.add_argument('--board', required=True, help='board name for output')
    ap.add_argument('--prefix', required=True, help='C name prefix')
    ap.add_argument('--source', action='append', default=[],
                    metavar='REV=TEXT', help='schematic of a revision '
                    'without a "revision" row')
    ap.add_argument('--c', help='write the C board descriptions here')
    ap.add_argument('--rst', help='write the pin map here')
    ap.add_argument('--check', action='store_true',
                    help='compare --c and --rst with what would be '
                    'written, and fail on any difference')
    args = ap.parse_args()
    args.source = dict(s.split('=', 1) for s in args.source)

    rows = read_nets(args.nets)
    pads = read_pinmux(args.pinmux, args.package)
    revs = sorted({rev for r in rows for rev in r['revs']})
    args.source = sources(rows, args)
    for rev in revs:
        if rev not in args.source:
            die('rev %s: no "revision" row and no --source %s=' % (rev,
                                                                   rev))
    descs = [(rev, check_rev(rows, rev, pads)) for rev in revs]
    with open(args.nets, 'rb') as f:
        digest = hashlib.sha256(f.read()).hexdigest()[:16]
    ok = True
    if args.c:
        ok &= emit(args.c, c_file(descs, args, pads, digest), args.check)
    if args.rst:
        ok &= emit(args.rst, rst(descs, args, pads), args.check)
    for rev, desc in descs:
        signal = [r for p in desc['conns'].values() for r in p.values()
                  if r['attrs']['role'] == 'signal']
        to_pad = sum(1 for r in signal if path_to_pad(desc, r['net'])[0])
        print('%s rev %s: %d connector pins, %d signal, %d reach a pad with '
              'the default jumpers; %d pads on nets; hash %s' % (
                  args.board, rev, sum(len(p) for p in desc['conns'].values()),
                  len(signal), to_pad, len(desc['pad_of']), digest))
    if not ok:
        sys.exit(1)


if __name__ == '__main__':
    main()
