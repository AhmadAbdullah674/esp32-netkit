#!/usr/bin/env python3
"""Answer the setup prompts of a board running net_provision.

Usage: board_setup.py PORT [--wifi FILE] [--set KEY=VALUE]... [--mac MODE]
                           [--wait TEXT]... [--timeout SECONDS]

--wifi FILE   two lines; the text before the colon is ignored:
                  WIFI SSID: my network
                  WIFI password: my password
              The password is never printed: the board echoes it as stars.
--wait TEXT   after setup, keep printing the board's output until one of the
              TEXTs appears. Exit code 0 if the first --wait text appeared.
"""
import argparse
import sys
import time

import serial


def read_credentials(path):
    values = []
    for line in open(path, encoding='utf-8'):
        line = line.rstrip('\r\n')
        if line.strip():
            values.append(line.split(':', 1)[1].strip() if ':' in line else line.strip())
    if len(values) < 2:
        sys.exit(f'ERROR: {path} must hold two lines: the network name, then the password.')
    return values[0], values[1]


def reset_board(ser):
    ser.dtr = False
    ser.rts = True          # pulse EN
    time.sleep(0.1)
    ser.rts = False


class SetupSession:
    """Feeds queued commands to the board's prompts. Call feed() with each chunk read."""

    def __init__(self, ser, commands, credentials=None):
        self.ser = ser
        self.commands = list(commands)      # lines for the "setup> " prompt
        self.credentials = credentials
        self.buf = b''
        self.pos = 0
        self.done = False
        self.error = None

    def _seen(self, text):
        i = self.buf.find(text, self.pos)
        if i < 0:
            return False
        self.pos = i + len(text)
        return True

    def feed(self, chunk):
        self.buf += chunk
        if self.done or self.error:
            return
        if self._seen(b'Press Enter within'):
            self.ser.write(b'\n')
        if self._seen(b'Wi-Fi name: '):
            if not self.credentials:
                self.error = 'the board has no Wi-Fi credentials. Run first: ./run.sh 04_wifi wifi-set'
                return
            self.ser.write(self.credentials[0].encode() + b'\n')
            if 'wifi' in self.commands:         # asked without our command: do not ask twice
                self.commands.remove('wifi')
        if self._seen(b'Password: '):
            self.ser.write(self.credentials[1].encode() + b'\n')
        if self._seen(b'not saved'):
            self.error = 'the board rejected a value (see its message above).'
            return
        if self._seen(b'setup> '):
            if self.commands:
                self.ser.write(self.commands.pop(0).encode() + b'\n')
            else:
                self.ser.write(b'\n')
                self.done = True


def run_setup(ser, commands, credentials, timeout, echo=True):
    """Reset the board and run the setup. Returns (ok, session)."""
    session = SetupSession(ser, commands, credentials)
    reset_board(ser)
    deadline = time.time() + timeout
    while time.time() < deadline and not session.done and not session.error:
        chunk = ser.read(4096)
        if chunk:
            if echo:
                sys.stdout.write(chunk.decode(errors='backslashreplace'))
                sys.stdout.flush()
            session.feed(chunk)
    if session.error:
        print(f'\nERROR: {session.error}', file=sys.stderr)
    elif not session.done:
        print('\nERROR: the board did not offer setup. Does this app call net_provision_serial()?',
              file=sys.stderr)
    return session.done and not session.error, session


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('port')
    ap.add_argument('--wifi', metavar='FILE')
    ap.add_argument('--set', action='append', default=[], metavar='KEY=VALUE')
    ap.add_argument('--mac', metavar='MODE')
    ap.add_argument('--wait', action='append', default=[], metavar='TEXT')
    ap.add_argument('--timeout', type=float, default=60)
    args = ap.parse_args()

    commands, credentials = [], None
    if args.wifi:
        credentials = read_credentials(args.wifi)
        commands.append('wifi')
    for item in args.set:
        if '=' not in item:
            sys.exit(f'ERROR: --set needs KEY=VALUE, got {item!r}')
        key, value = item.split('=', 1)
        commands.append(f'set {key} {value}')
    if args.mac:
        commands.append(f'mac {args.mac}')

    with serial.Serial(args.port, 115200, timeout=0.2) as ser:
        ok, session = run_setup(ser, commands, credentials, args.timeout)
        if not ok:
            return 1
        if not args.wait:
            print('\nSettings stored.')
            return 0
        waits = [w.encode() for w in args.wait]
        tail = session.buf[session.pos:]
        deadline = time.time() + args.timeout
        while time.time() < deadline:
            for n, w in enumerate(waits):
                if w in tail:
                    time.sleep(0.3)
                    sys.stdout.write(ser.read(4096).decode(errors='replace'))
                    return 0 if n == 0 else 1
            chunk = ser.read(4096)
            if chunk:
                sys.stdout.write(chunk.decode(errors='backslashreplace'))
                sys.stdout.flush()
                tail += chunk
        print('\nERROR: timed out waiting for the board.', file=sys.stderr)
        return 2


if __name__ == '__main__':
    sys.exit(main())
