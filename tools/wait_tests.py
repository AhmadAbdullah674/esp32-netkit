#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""Reset the board, print its output, and exit 0/1 on the app_tests result.

Usage: wait_tests.py PORT [TIMEOUT_SECONDS]
"""
import sys
import time

import serial

MARKER = b'APP_TESTS DONE: '


def main() -> int:
    port = sys.argv[1]
    timeout = float(sys.argv[2]) if len(sys.argv) > 2 else 120.0

    with serial.Serial(port, 115200, timeout=0.2) as ser:
        # Pulse EN through RTS to reset the board.
        ser.dtr = False
        ser.rts = True
        time.sleep(0.1)
        ser.rts = False

        deadline = time.time() + timeout
        buf = b''
        while time.time() < deadline:
            chunk = ser.read(4096)
            if chunk:
                sys.stdout.write(chunk.decode(errors='backslashreplace'))
                sys.stdout.flush()
                buf += chunk
            pos = buf.find(MARKER)
            if pos >= 0 and b'\n' in buf[pos:]:
                return 0 if buf[pos + len(MARKER):].startswith(b'PASS') else 1

    print(f'\nERROR: no test result within {timeout:.0f} s (crash or hang?)', file=sys.stderr)
    return 2


if __name__ == '__main__':
    sys.exit(main())
