#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""
Extract the MPC5744P pin functions from the reference manual.

This file belongs to the e200 fork of QEMU and is not an upstream QEMU
file.

Source: MPC5744P Reference Manual, Rev. 6, 06/2016, Table 4-7 "Pin
muxing" (section 4.3.5) and Table 4-8 "Ports - Not Implemented". The
input is the text of the manual as "pdftotext -layout" writes it:

  pdftotext -layout reference/MPC5744PRM-cankao.pdf rm.txt
  plans/tools/mpc5744p_pinmux.py rm.txt --tsv plans/mpc5744p-pinmux.tsv \
      --c hw/gpio/mpc5744p_pinmux.c.inc

Every row of the table becomes one line of the TSV: a pad, the MSCR or
IMCR that selects the function, the SSS value, the signal, the module,
the direction and the pin of the pad in both packages. Nothing is added
that the table does not say; a row the script cannot read stops it.
"""

import argparse
import hashlib
import re
import sys

SOURCE = 'MPC5744PRM Rev. 6 Table 4-7'

# The first cell of a pad: "A[0]", "NMI_B", or the first line of a wrapped
# name, as in "RDY_" over "B/I[4]". The MSCR number then names the pad.
PORT_RE = re.compile(r'^\s{0,12}(?:([A-J])\[(\d+)\]|(NMI_B)|(\w+))'
                     r'\s+MSCR\[(\d+)\]')
REG_RE = re.compile(r'(MSCR|IMCR)\[(\d+)\]')
SSS_RE = re.compile(r'^([01]{1,4})(?:-([01]{4}))?$')
PAGE_RE = re.compile(r'^(?:NXP Semiconductors\s+(\d+)|'
                     r'(\d+)\s+NXP Semiconductors)\s*$')
DIRS = ('I/O', 'I', 'O', '—')
FOOTNOTE_RE = re.compile(r'^(.*\])(\d{1,2})$')


def tokens(line):
    """The words of a line with the column each starts in."""
    return [(m.start(), m.group()) for m in re.finditer(r'\S+', line)]


def die(lineno, line, why):
    sys.exit('%s: line %d: %s\n  %s' % (sys.argv[0], lineno, why, line))


def split_footnote(signal):
    m = FOOTNOTE_RE.match(signal)
    if m:
        return m.group(1), m.group(2)
    return signal, ''


def parse(text):
    lines = text.splitlines()
    try:
        first = next(i for i, l in enumerate(lines)
                     if l.strip() == 'Table 4-7. Pin muxing')
        last = next(i for i, l in enumerate(lines)
                    if l.strip() == 'Table 4-8. Ports - Not Implemented')
    except StopIteration:
        sys.exit('Table 4-7 or Table 4-8 not found: is this MPC5744PRM '
                 'Rev. 6 from pdftotext -layout?')

    # The page a line is on is printed in the footer of that page
    page_of = {}
    start = first
    for i in range(first, last):
        m = PAGE_RE.match(lines[i])
        if m:
            page = int(m.group(1) or m.group(2))
            for j in range(start, i + 1):
                page_of[j] = page
            start = i + 1

    rows = []
    pad = None
    reg = None
    row = None
    for i in range(first, last):
        line = lines[i]
        toks = tokens(line)
        if not toks or PAGE_RE.match(line):
            continue
        if re.match(r'^1\. Selecting an alternative function', line):
            break

        m = PORT_RE.match(line)
        if m:
            mscr = int(m.group(5))
            if m.group(3):
                pad = dict(name='NMI_B', port='', bit='')
            else:
                port = m.group(1) or chr(ord('A') + mscr // 16)
                bit = m.group(2) or str(mscr % 16)
                pad = dict(name='P%s%s' % (port, bit), port=port, bit=bit)
            pad.update(mscr=mscr, lqfp144='', bga257='')
            toks = toks[1:]

        m = REG_RE.match(toks[0][1])
        if m and len(toks) > 1 and SSS_RE.match(toks[1][1]):
            if pad is None:
                die(i + 1, line, 'a register before the first pad')
            reg = (m.group(1), int(m.group(2)))
            toks = toks[1:]
        elif m:
            die(i + 1, line, 'a register without an SSS value')

        m = SSS_RE.match(toks[0][1])
        if not m or reg is None or len(toks) < 3:
            # What is left of a wrapped cell: the signal and the module
            if 'Table continues' in line:
                row = None
            if row:
                for col, word in toks:
                    if word.startswith('(Default)'):
                        row['default'] = '1'
                    elif abs(col - row['_col']) <= 1:
                        row['more'] += word
                    elif (abs(col - row['_mcol']) <= 1 and
                          not row['module'].startswith('SIUL2-')):
                        row['module'] += word
            continue

        lo = m.group(1).zfill(4)
        hi = m.group(2) or lo
        rest = toks[1:]
        ndir = max((n for n, (_, w) in enumerate(rest) if w in DIRS),
                   default=None)
        if ndir is None or ndir < 2:
            die(i + 1, line, 'no direction')
        signal, note = split_footnote(rest[0][1])
        module = rest[1][1]
        if module.endswith('-'):
            module += signal
        direction = rest[ndir][1].replace('—', '-')
        for _, word in rest[ndir + 1:]:
            if word.isdigit():
                pad['lqfp144'] = word
            elif re.match(r'^[A-U]\d{1,2}$', word):
                pad['bga257'] = word
            else:
                die(i + 1, line, 'not a pin or a ball: ' + word)
        row = dict(pad=pad, reg=reg[0], regnum=reg[1], sss=lo, sss_last=hi,
                   signal=signal.replace('—', '-'), more='',
                   module=module.replace('—', '-'), dir=direction,
                   note=note, default='', page=page_of.get(i, 0),
                   _col=rest[0][0], _mcol=rest[1][0])
        rows.append(row)

    # A second line in the signal cell is the rest of a long name, or,
    # after a complete "GPI[n]" or "GPIO[n]", the analog signal of the pad
    for r in rows:
        if r['more'] and not r['signal'].endswith(']'):
            r['signal'] += r['more']
            r['more'] = ''

    # Table 4-8: the ports that have no pad and no registers
    absent = []
    for line in lines[last + 2:last + 20]:
        m = re.match(r'^\s+([A-J])\s+(\S+)\s*$', line)
        if not m:
            break
        for item in re.findall(r'\[\d+:\d+\]|\d+', m.group(2)):
            n = [int(x) for x in re.findall(r'\d+', item)]
            absent += ['P%s%d' % (m.group(1), b)
                       for b in range(n[0], n[-1] + 1)]
    return rows, absent


def check(rows, absent):
    """What must hold if the table was read whole."""
    pads = {}
    for r in rows:
        pads.setdefault(r['pad']['name'], r['pad'])
    mscrs = sorted(p['mscr'] for p in pads.values())
    if len(mscrs) != len(set(mscrs)):
        sys.exit('an MSCR is used by two pads')
    for name, p in pads.items():
        number = (ord(p['port'] or 'A') - 65) * 16 + int(p['bit'] or 0)
        if p['port'] and p['mscr'] != number:
            sys.exit('%s: MSCR[%d] is not its pad number' % (name, p['mscr']))
        if not p['bga257']:
            sys.exit('%s: no 257MAPBGA ball' % name)
        if name in absent:
            sys.exit('%s: in Table 4-7 and in Table 4-8' % name)
        own = [r for r in rows if r['pad'] is p and r['reg'] == 'MSCR']
        if not any(r['sss'] == '0000' for r in own):
            sys.exit('%s: no function for SSS 0000' % name)
    balls = [p['bga257'] for p in pads.values()]
    pins = [p['lqfp144'] for p in pads.values() if p['lqfp144']]
    if len(balls) != len(set(balls)) or len(pins) != len(set(pins)):
        sys.exit('a pin or a ball is used by two pads')
    # Ports A to J, 16 each; NMI_B has the MSCR of the absent J[10]
    if len(pads) - 1 + len(absent) != 10 * 16:
        sys.exit('Tables 4-7 and 4-8 do not add up to ports A to J')
    return pads


COLUMNS = ('pad', 'mscr', 'lqfp144', 'bga257', 'reg', 'regnum', 'sss',
           'sss_last', 'signal', 'signal_more', 'module', 'dir', 'default',
           'footnote', 'rm_page')


def tsv(rows, absent):
    out = ['# SPDX-License-' 'Identifier: GPL-2.0-or-later',
           '# MPC5744P pin functions, from %s (pages 107-135).' % SOURCE,
           '# Generated by plans/tools/mpc5744p_pinmux.py; do not edit.',
           '# A pad without lqfp144 has no pin in the 144LQFP package.',
           '# signal "-" with module "Reserved": the pad is in a null state',
           '# (footnote 1). sss to sss_last is the range of one row.',
           '# No pad and no registers (Table 4-8): ' + ' '.join(absent),
           '\t'.join(COLUMNS)]
    for r in rows:
        p = r['pad']
        out.append('\t'.join(str(x) for x in (
            p['name'], p['mscr'], p['lqfp144'], p['bga257'], r['reg'],
            r['regnum'], r['sss'], r['sss_last'], r['signal'], r['more'],
            r['module'], r['dir'], r['default'], r['note'], r['page'])))
    return '\n'.join(out) + '\n'


def c_table(rows, pads, digest):
    out = ['/*',
           ' * MPC5744P pin functions (e200 fork; not an upstream QEMU file)',
           ' *',
           ' * Generated by plans/tools/mpc5744p_pinmux.py from',
           ' * %s; do not edit.' % SOURCE,
           ' *',
           ' * SPDX-License-' 'Identifier: GPL-2.0-or-later',
           ' */',
           '',
           '#define MPC5744P_PINMUX_HASH "%s"' % digest,
           '',
           '/*',
           ' * The pads that exist: the pin in the 144LQFP package, 0 if the',
           ' * pad is on the 257MAPBGA only, the ball there, and whether the',
           ' * pad is input only (its SSS 0000 function is a GPI)',
           ' */',
           'static const MPC57xxPad mpc5744p_pads[] = {']
    for p in sorted(pads.values(), key=lambda p: p['mscr']):
        gpi = any(r['pad'] is p and r['reg'] == 'MSCR' and
                  r['sss'] == '0000' and r['dir'] == 'I' for r in rows)
        out.append('    { %3d, "%s", %3d, "%s", "-", %s },' % (
            p['mscr'], p['name'], int(p['lqfp144'] or 0), p['bga257'],
            'true' if gpi else 'false'))
    out += ['};', '',
            '/*',
            ' * The function MSCR[SSS] gives a pad; a value that is not here',
            ' * is reserved (Table 4-7, footnote 1)',
            ' */',
            'static const MPC57xxPadFunction mpc5744p_pad_functions[] = {']
    for r in rows:
        if r['reg'] != 'MSCR' or r['module'] == 'Reserved':
            continue
        for sss in range(int(r['sss'], 2), int(r['sss_last'], 2) + 1):
            out.append('    { %3d, %2d, "%s", "%s", "%s" },' % (
                r['pad']['mscr'], sss, r['signal'], r['module'], r['dir']))
    out += ['};', '',
            '/* The module input IMCRn[SSS] connects to a pad */',
            'static const MPC57xxInputFunction mpc5744p_input_functions[] = {']
    for r in rows:
        if r['reg'] != 'IMCR' or r['module'] == 'Reserved':
            continue
        for sss in range(int(r['sss'], 2), int(r['sss_last'], 2) + 1):
            out.append('    { %3d, %2d, %3d, "%s", "%s" },' % (
                r['regnum'], sss, r['pad']['mscr'], r['signal'],
                r['module']))
    out += ['};', '']
    return '\n'.join(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('text', help='the manual from pdftotext -layout')
    ap.add_argument('--tsv', help='write the table of every row here')
    ap.add_argument('--c', help='write the C table of the pads here')
    args = ap.parse_args()

    with open(args.text, encoding='utf-8') as f:
        rows, absent = parse(f.read())
    pads = check(rows, absent)
    table = tsv(rows, absent)
    digest = hashlib.sha256(table.encode()).hexdigest()[:16]
    if args.tsv:
        with open(args.tsv, 'w', encoding='utf-8') as f:
            f.write(table)
    if args.c:
        with open(args.c, 'w', encoding='utf-8') as f:
            f.write(c_table(rows, pads, digest))
    print('%d pads (%d in the 144LQFP), %d rows, %d ports without a pad, '
          'hash %s' % (len(pads), sum(1 for p in pads.values() if p['lqfp144']),
                       len(rows), len(absent), digest))


if __name__ == '__main__':
    main()
