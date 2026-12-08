#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""
Extract the MPC5748G pin functions from the reference manual.

This file belongs to the e200 fork of QEMU and is not an upstream QEMU
file.

Source: MPC5748G Reference Manual, Rev. 7.1, 01/2019. Chapter 4 does not
print the pin table; it points at the spreadsheet attached to the PDF,
"IO_Signal_Description_and_Input_Multiplexing_Tables_Rev6.xlsx"
(document MPC5748G_RMS, Rev. 3.0.5, its "IO Signal Table" and "Input
Muxing" sheets). The script takes the PDF, or the spreadsheet that
pdfdetach saved from it:

  plans/tools/mpc5748g_pinmux.py reference/MPC5748GRM.pdf \
      --tsv plans/mpc5748g-pinmux.tsv --c hw/gpio/mpc5748g_pinmux.c.inc

Every row of the IO Signal Table becomes one line of the TSV: a pad, the
MSCR or IMCR that selects the function, the SSS value, the signal, the
module, the direction and the pin of the pad in the three packages.
"Input Muxing" is read as a second source for every IMCR row, and the
two must agree. Nothing is added that the sheets do not say; a row the
script cannot read stops it.

IMCR numbers: the IO Signal Table numbers the IMCRs from 512, as MSCRs
(revision 3.0.1 of the spreadsheet), and the RM registers are IMCR0 to
IMCR511. The RM's example in 4.1.1 (CAN0RX, "700", IMCR[188]) and the
"Input Muxing" sheet subtract 512; the sentence in the same note that
pairs MSCR 513 with IMCR 0 does not, and is not followed here.
"""

import argparse
import hashlib
import os
import re
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
import zipfile

SOURCE = ('MPC5748GRM Rev. 7.1, attachment '
          'IO_Signal_Description_and_Input_Multiplexing_Tables_Rev6.xlsx')
ATTACHMENT = 'IO_Signal_Description_and_Input_Multiplexing_Tables_Rev6.xlsx'
NS = '{http://schemas.openxmlformats.org/spreadsheetml/2006/main}'
REL = '{http://schemas.openxmlformats.org/officeDocument/2006/relationships}'

NUM_MSCR = 264
NUM_IMCR = 512
IMCR_BASE = 512

# Rows where the two sheets disagree, settled by the sheet that agrees with
# itself: {IO Signal Table row: (IMCR, why)}. Any other disagreement stops
# the script.
ERRATA = {
    1079: (91, 'IO Signal Table has 602 (IMCR90, E2UC_18_Y); Input Muxing '
               'has E2UC_19_Y as IMCR91 (603), PJ[0] at SSS 0101'),
}

PORT_RE = re.compile(r'^P([A-Z])\[(\d+)\]$')
SSS_RE = re.compile(r'^([01]{4})_([01]{4})$')
DIRS = ('I/O', 'I', 'O')


def die(why):
    sys.exit('%s: %s' % (os.path.basename(sys.argv[0]), why))


def column(ref):
    n = 0
    for ch in re.match(r'[A-Z]+', ref).group():
        n = n * 26 + ord(ch) - 64
    return n - 1


def read_xlsx(path):
    """The sheets of a workbook as {name: [(row number, [cells])]}."""
    z = zipfile.ZipFile(path)
    strings = []
    if 'xl/sharedStrings.xml' in z.namelist():
        root = ET.fromstring(z.read('xl/sharedStrings.xml'))
        for si in root.iter(NS + 'si'):
            strings.append(''.join(t.text or '' for t in si.iter(NS + 't')))
    wb = ET.fromstring(z.read('xl/workbook.xml'))
    rels = ET.fromstring(z.read('xl/_rels/workbook.xml.rels'))
    target = {r.get('Id'): r.get('Target') for r in rels}
    sheets = {}
    for s in wb.find(NS + 'sheets'):
        rows = []
        root = ET.fromstring(z.read('xl/' + target[s.get(REL + 'id')]))
        for row in root.iter(NS + 'row'):
            cells = {}
            for c in row.iter(NS + 'c'):
                v = c.find(NS + 'v')
                if c.get('t') == 's' and v is not None:
                    val = strings[int(v.text)]
                elif c.get('t') == 'inlineStr':
                    val = ''.join(t.text or '' for t in c.iter(NS + 't'))
                else:
                    val = v.text if v is not None else ''
                cells[column(c.get('r'))] = ' '.join(val.split())
            if cells:
                rows.append((int(row.get('r')),
                             [cells.get(i, '') for i in range(max(cells) + 1)]))
        sheets[s.get('name').strip()] = rows
    return sheets


def attachment(pdf, tmp):
    out = os.path.join(tmp, ATTACHMENT)
    subprocess.run(['pdfdetach', '-savefile', ATTACHMENT, '-o', out, pdf],
                   check=True, stderr=subprocess.DEVNULL)
    return out


def header(rows, first):
    """The column of each heading in the heading row that starts with @first."""
    for n, cells in rows:
        if cells and first in cells:
            return n, {name: i for i, name in enumerate(cells) if name}
    die('no heading row with "%s"' % first)


def cell(cells, cols, name):
    i = cols[name]
    return cells[i] if i < len(cells) else ''


def sss_value(text, where):
    m = SSS_RE.match(text)
    if not m:
        die('%s: SSS "%s" is not 0000_xxxx' % (where, text))
    if m.group(1) != '0000':
        die('%s: SSS "%s" is wider than 4 bits' % (where, text))
    return m.group(2)


def parse_io(rows):
    head, cols = header(rows, 'Port')
    for name in ('SIUL MSCR#', 'MSCR SSS', 'Function', 'Module',
                 'Description', 'Direction', 'Pad Type', '176LQFP',
                 '256MAPBGA', '324MAPBGA', 'I/O Power Domain',
                 'Pad State During Reset2,3', 'Pad State After Reset'):
        if name not in cols:
            die('IO Signal Table has no column "%s"' % name)
    pads, out = {}, []
    for n, cells in rows:
        if n <= head:
            continue
        port = cell(cells, cols, 'Port')
        if port.startswith('Notes'):
            break
        if not port:
            if any(cells):
                die('IO Signal Table row %d: no port: %s' % (n, cells))
            continue
        m = PORT_RE.match(port)
        if not m:
            die('IO Signal Table row %d: port "%s"' % (n, port))
        name = 'P%s%s' % m.groups()
        where = 'IO Signal Table row %d (%s)' % (n, port)
        number = cell(cells, cols, 'SIUL MSCR#')
        sss = cell(cells, cols, 'MSCR SSS')
        signal = cell(cells, cols, 'Function')
        direction = cell(cells, cols, 'Direction')
        note = ''
        if not direction and ((number and int(number) >= IMCR_BASE) or
                              sss == '-'):
            # Five input rows leave the cell empty; an IMCR selects an input
            direction, note = 'I', 'direction empty in the sheet'
        if direction not in DIRS:
            die('%s: direction "%s"' % (where, direction))
        row = dict(pad=name, signal=signal,
                   module=cell(cells, cols, 'Module'),
                   desc=cell(cells, cols, 'Description'),
                   dir=direction, note=note, src=n)
        if number and int(number) < IMCR_BASE:
            mscr = int(number)
            if name in pads:
                die('%s: second MSCR row for the pad' % where)
            if mscr != (ord(m.group(1)) - 65) * 16 + int(m.group(2)):
                die('%s: MSCR %d is not its port number' % (where, mscr))
            # An input-only pad (GPI) has no output selection: SSS "-"
            input_only = sss == '-'
            pads[name] = dict(
                name=name, mscr=mscr, input_only=input_only,
                lqfp176=cell(cells, cols, '176LQFP'),
                bga256=cell(cells, cols, '256MAPBGA'),
                bga324=cell(cells, cols, '324MAPBGA'),
                pad_type=cell(cells, cols, 'Pad Type'),
                domain=cell(cells, cols, 'I/O Power Domain'),
                reset=cell(cells, cols, 'Pad State During Reset2,3'),
                after=cell(cells, cols, 'Pad State After Reset'),
                src=n)
            if input_only and direction != 'I':
                die('%s: no SSS but direction %s' % (where, direction))
            row.update(reg='MSCR', regnum=mscr,
                       sss='-' if input_only else sss_value(sss, where))
        elif name not in pads:
            die('%s: function before the pad row' % where)
        elif number:
            imcr = int(number) - IMCR_BASE
            if n in ERRATA:
                imcr, row['note'] = ERRATA[n]
            if not 0 <= imcr < NUM_IMCR:
                die('%s: IMCR %d out of range' % (where, imcr))
            row.update(reg='IMCR', regnum=imcr, sss=sss_value(sss, where))
        elif sss == '-':
            # Wired to the pad whatever the MSCRs and IMCRs say
            row.update(reg='-', regnum='', sss='-')
        else:
            row.update(reg='MSCR', regnum=pads[name]['mscr'],
                       sss=sss_value(sss, where))
        row['mscr'] = pads[name]['mscr']
        out.append(row)
    return pads, out


def parse_muxing(rows):
    """{(IMCR, SSS): (module, input, source instance, source signal)}"""
    head, cols = header(rows, 'Instance')
    sources, reserved = {}, set()
    module = signal = imcr = None
    for n, cells in rows:
        if n <= head or not any(cells):
            continue
        inst = cells[1] if len(cells) > 1 else ''
        if inst == 'Reserved':
            lo, _, hi = cells[3].partition('-')
            reserved.update(range(int(lo), int(hi or lo) + 1))
            imcr = None
        elif inst:
            module, signal = inst, cells[2]
            imcr = int(cells[3])
            if int(cells[4]) != imcr + IMCR_BASE:
                die('Input Muxing row %d: IMCR %s is not %s - 512'
                    % (n, cells[3], cells[4]))
        if imcr is None or len(cells) < 8:
            continue
        sss = sss_value(cells[5], 'Input Muxing row %d' % n)
        sources[(imcr, sss)] = (module, signal, cells[6], cells[7])
    if any(imcr in reserved for imcr, _ in sources):
        die('Input Muxing selects a source for a reserved IMCR')
    return sources


def check(pads, rows, sources):
    if len(pads) != NUM_MSCR or sorted(p['mscr'] for p in pads.values()) \
            != list(range(NUM_MSCR)):
        die('the pads are not MSCR0 to MSCR%d' % (NUM_MSCR - 1))
    for name, p in pads.items():
        if not p['input_only'] and not any(
                r['pad'] == name and r['reg'] == 'MSCR' and
                r['sss'] == '0000' for r in rows):
            die('%s: no function for SSS 0000' % name)
        if p['input_only'] and any(r['pad'] == name and r['reg'] == 'MSCR'
                                   and r['sss'] != '-' for r in rows):
            die('%s: an input-only pad with an output function' % name)
    for pkg in ('lqfp176', 'bga256', 'bga324'):
        pins = [p[pkg] for p in pads.values() if p[pkg] not in ('', '-')]
        if len(pins) != len(set(pins)):
            die('a %s pin is used by two pads' % pkg)
    seen = set()
    for r in rows:
        if r['reg'] == 'MSCR' and r['sss'] != '-':
            key = (r['mscr'], r['sss'])
            if key in seen:
                die('MSCR%d SSS %s selects two functions' % key)
            seen.add(key)
        if r['reg'] != 'IMCR':
            continue
        src = sources.get((r['regnum'], r['sss']))
        port = 'P%s[%s]' % (r['pad'][1], r['pad'][2:])
        if not src or src[2] != 'IO_PAD' or src[3] != port or \
                src[1] != r['signal']:
            die('IO Signal Table row %d: %s IMCR%d SSS %s is %s in Input '
                'Muxing' % (r['src'], r['signal'], r['regnum'], r['sss'], src))


COLUMNS = ('pad', 'mscr', 'lqfp176', 'bga256', 'bga324', 'reg', 'regnum',
           'sss', 'signal', 'module', 'dir', 'description', 'note',
           'source_row')


def tsv(pads, rows):
    out = ['# SPDX-License-' 'Identifier: GPL-2.0-or-later',
           '# MPC5748G pin functions, from %s,' % SOURCE,
           '# sheet "IO Signal Table" (source_row is its row number).',
           '# Generated by plans/tools/mpc5748g_pinmux.py; do not edit.',
           '# reg MSCR: the pad\'s MSCR[SSS] selects the output function;',
           '# reg IMCR: IMCRn[SSS] (n from 0) connects the pad to that',
           '# module input; reg "-": wired to the pad, no selection.',
           '# A pin of "-" or empty: the pad is not bonded in that package.',
           '\t'.join(COLUMNS)]
    for r in rows:
        p = pads[r['pad']]
        out.append('\t'.join(str(x) for x in (
            p['name'], p['mscr'], p['lqfp176'], p['bga256'], p['bga324'],
            r['reg'], r['regnum'], r['sss'], r['signal'], r['module'],
            r['dir'], r['desc'], r['note'], r['src'])))
    return '\n'.join(out) + '\n'


def pin(text):
    return int(text) if text.isdigit() else 0


def c_string(text):
    return '"%s"' % text.replace('\\', '\\\\').replace('"', '\\"')


def c_table(pads, rows, digest):
    out = ['/*',
           ' * MPC5748G pin functions (e200 fork; not an upstream QEMU file)',
           ' *',
           ' * Generated by plans/tools/mpc5748g_pinmux.py from the',
           ' * IO Signal Table attached to MPC5748GRM Rev. 7.1; do not edit.',
           ' *',
           ' * SPDX-License-' 'Identifier: GPL-2.0-or-later',
           ' */',
           '',
           '#define MPC5748G_PINMUX_HASH "%s"' % digest,
           '',
           '/*',
           ' * The pads by MSCR: the pin in the 176 LQFP-EP (0: not bonded',
           ' * there), the balls of the 256 and 324 MAPBGA ("-": none), and',
           ' * whether the pad is input only (GPI, no output selection)',
           ' */',
           'static const MPC57xxPad mpc5748g_pads[] = {']
    for p in sorted(pads.values(), key=lambda p: p['mscr']):
        out.append('    { %3d, "%s", %3d, %s, %s, %s },' % (
            p['mscr'], p['name'], pin(p['lqfp176']),
            c_string(p['bga256'] or '-'), c_string(p['bga324'] or '-'),
            'true' if p['input_only'] else 'false'))
    out += ['};', '',
            '/* The output function MSCR[SSS] gives a pad */',
            'static const MPC57xxPadFunction mpc5748g_pad_functions[] = {']
    for r in rows:
        if r['reg'] == 'MSCR' and r['sss'] != '-':
            out.append('    { %3d, %2d, %s, %s, "%s" },' % (
                r['mscr'], int(r['sss'], 2), c_string(r['signal']),
                c_string(r['module']), r['dir']))
    out += ['};', '',
            '/* The module input IMCRn[SSS] connects to a pad */',
            'static const MPC57xxInputFunction mpc5748g_input_functions[] = {']
    for r in rows:
        if r['reg'] == 'IMCR':
            out.append('    { %3d, %2d, %3d, %s, %s },' % (
                r['regnum'], int(r['sss'], 2), r['mscr'],
                c_string(r['signal']), c_string(r['module'])))
    out += ['};', '']
    return '\n'.join(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('source', help='MPC5748GRM PDF, or its attachment')
    ap.add_argument('--tsv', help='write the table of every row here')
    ap.add_argument('--c', help='write the C tables for the SIUL2 here')
    args = ap.parse_args()

    with tempfile.TemporaryDirectory() as tmp:
        path = args.source
        if path.lower().endswith('.pdf'):
            path = attachment(path, tmp)
        sheets = read_xlsx(path)
    for name in ('IO Signal Table', 'Input Muxing'):
        if name not in sheets:
            die('no sheet "%s": is this the MPC5748GRM attachment?' % name)
    pads, rows = parse_io(sheets['IO Signal Table'])
    sources = parse_muxing(sheets['Input Muxing'])
    check(pads, rows, sources)
    table = tsv(pads, rows)
    digest = hashlib.sha256(table.encode()).hexdigest()[:16]
    if args.tsv:
        with open(args.tsv, 'w', encoding='utf-8') as f:
            f.write(table)
    if args.c:
        with open(args.c, 'w', encoding='utf-8') as f:
            f.write(c_table(pads, rows, digest))
    bonded = sum(1 for p in pads.values() if pin(p['lqfp176']))
    print('%d pads (%d in the 176 LQFP-EP), %d rows (%d MSCR, %d IMCR, '
          '%d wired), hash %s' % (
              len(pads), bonded, len(rows),
              sum(r['reg'] == 'MSCR' for r in rows),
              sum(r['reg'] == 'IMCR' for r in rows),
              sum(r['reg'] == '-' for r in rows), digest))


if __name__ == '__main__':
    main()
