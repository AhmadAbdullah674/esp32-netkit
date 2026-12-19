#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""Symbol reports for analyze.sh, read from `nm -S -C -l` output on stdin.

  symtool.py symbols ROOT N [PATTERN]
  symtool.py where   ROOT NAME
"""
import re
import sys

TYPES = {
    't': 'code', 'w': 'code (weak)',
    'd': 'data (flash + RAM)', 'b': 'zeroed RAM', 'r': 'constant (flash)',
    'v': 'data (weak)',
}
LINE = re.compile(r'^([0-9a-f]+) ([0-9a-f]+) (\S) ([^\t]+)(?:\t(.*))?$')
MAX_SIZE = 16 * 1024 * 1024   # larger "sizes" are linker script values, not objects


def parse(root):
    for raw in sys.stdin:
        m = LINE.match(raw.rstrip('\n'))
        if not m:
            continue
        addr, size, kind, name, src = m.groups()
        size = int(size, 16)
        if size == 0 or size > MAX_SIZE:
            continue
        src = (src or '').replace(root.rstrip('/') + '/', '')
        if '/builds/idf/' in src:            # toolchain's C library: path is not on this machine
            src = 'libc: ' + src.rsplit('/', 1)[-1]
        yield int(addr, 16), size, kind, name, src


def main():
    cmd, root = sys.argv[1], sys.argv[2]
    syms = list(parse(root))

    if cmd == 'symbols':
        count = int(sys.argv[3])
        pattern = sys.argv[4].lower() if len(sys.argv) > 4 else ''
        seen, rows = set(), []
        for addr, size, kind, name, src in sorted(syms, key=lambda s: -s[1]):
            if (addr, size) in seen:          # aliases of one object
                continue
            if pattern and pattern not in name.lower() and pattern not in src.lower():
                continue
            seen.add((addr, size))
            rows.append((size, kind, name, src))
        print(f'{"bytes":>8}  {"kind":<18}  symbol  (source)')
        for size, kind, name, src in rows[:count]:
            print(f'{size:>8}  {TYPES.get(kind.lower(), kind):<18}  {name}' + (f'  ({src})' if src else ''))
        print(f'{sum(r[0] for r in rows):>8}  total of {len(rows)} matching symbols')
        return 0

    if cmd == 'where':
        hits = [s for s in syms if s[3] == sys.argv[3]]
        if not hits:
            return 1
        for addr, size, kind, name, src in hits:
            print(f'address 0x{addr:08x}')
            print(f'size    {size} bytes')
            print(f'kind    {TYPES.get(kind.lower(), kind)}' + ('' if kind.isupper() else ', file-local (static)'))
            if src:
                print(f'source  {src}')
        return 0

    return 2


if __name__ == '__main__':
    sys.exit(main())
