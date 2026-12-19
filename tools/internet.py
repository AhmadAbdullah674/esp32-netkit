#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""Run the internet tests (app_tests/internet): the board against public web sites.

Usage: internet.py PORT [--root FILE] [--timeout SECONDS]

1. Restarts the board and stores the root certificates in FILE (default:
   app_tests/internet/root_ca.pem) on the board as certs/root_ca.pem,
   through its setup prompt. They decide which sites the board accepts.
2. Prints what the board prints and waits for the result line.

Exit code 0 if all tests passed.
"""
import argparse
import os
import sys
import time

import serial

import board_setup

HERE = os.path.dirname(os.path.abspath(__file__))
MARKER = b'APP_TESTS DONE: '


def main() -> int:
    ap = argparse.ArgumentParser(description='Run the internet tests on the board.')
    ap.add_argument('port')
    ap.add_argument('--root', metavar='FILE',
                    default=os.path.join(HERE, '..', 'app_tests', 'internet', 'root_ca.pem'))
    ap.add_argument('--timeout', type=float, default=180)
    args = ap.parse_args()

    if not os.path.isfile(args.root):
        sys.exit(f'ERROR: no root certificate at {args.root}. Make it with:\n'
                 f'  tools/site_root.py google.com --out {args.root}')
    print(f'Root certificate for the board: {os.path.relpath(args.root)}')
    command = board_setup.put_command(args.root, 'certs/root_ca.pem')

    with serial.Serial(args.port, 115200, timeout=0.2) as ser:
        ok, session = board_setup.run_setup(ser, [command], None, 60)
        if not ok:
            return 1
        buf = session.buf[session.pos:]
        deadline = time.time() + args.timeout
        while time.time() < deadline:
            pos = buf.find(MARKER)
            if pos >= 0 and b'\n' in buf[pos:]:
                return 0 if buf[pos + len(MARKER):].startswith(b'PASS') else 1
            chunk = ser.read(4096)
            if chunk:
                sys.stdout.write(chunk.decode(errors='backslashreplace'))
                sys.stdout.flush()
                buf += chunk

    print(f'\nERROR: no test result within {args.timeout:.0f} s (crash or hang?)', file=sys.stderr)
    return 2


if __name__ == '__main__':
    sys.exit(main())
