#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""Run the integration tests: board on Wi-Fi against servers on this computer.

Usage: integration.py PORT [--port 7777] [--timeout 420]

Makes the test certificates (tools/make_certs.py), starts the test servers
(tools/echo_server.py on PORT to PORT+3, tools/test_server.py on PORT+4 to
PORT+8 and PORT+13 and PORT+14, tools/h2_server.py on PORT+9 and PORT+10,
tools/grpc_server.py on PORT+11 and PORT+12), tells the board this computer's
address through the setup prompt (settings test.host and test.port), then
prints the board's output until the result line. When the board announces its
own server, the checks of tools/board_client.py are run against it and the
outcome is sent to the board.
Exit code 0 = all tests passed.
"""
import argparse
import os
import socket
import sys
import time

import serial

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import board_client     # noqa: E402
import board_setup      # noqa: E402
import echo_server      # noqa: E402
import kit_env          # noqa: E402
import make_certs       # noqa: E402
import test_server      # noqa: E402

MARKER = b'APP_TESTS DONE: '
SERVER_READY = b'SERVER TEST READY '
WEB_OFFSET = 4          # test_server.py's ports start here, after echo_server.py's
H2_OFFSET = 9           # h2_server.py: HTTP/2 over TLS, and without TLS on the next port
GRPC_OFFSET = 11        # grpc_server.py: gRPC over TLS, and without TLS on the next port
LAST_OFFSET = WEB_OFFSET + max(offset for offset, _ in test_server.RELAYS)


def wait_reachable(host, port, seconds=20):
    """Try to connect until it works. The first attempt can fail while the
    computer still looks for the board on the network (or asks for permission)."""
    deadline = time.time() + seconds
    while True:
        try:
            socket.create_connection((host, port), timeout=3).close()
            return True
        except OSError as e:
            if time.time() > deadline:
                print(f'  connecting to {host}:{port}: {e}')
                return False
            time.sleep(1)


def check_board_server(line, certs_dir):
    """The board runs its server: check it from here and tell it the outcome."""
    host, http_port, https_port = line.split()[:3]
    print(f'\n--- checking the board\'s server at {host} from this computer ---', flush=True)
    if not wait_reachable(host, int(http_port)):
        print('ERROR: this computer cannot open a connection to the board.\n'
              '  On macOS: System Settings > Privacy & Security > Local Network, and allow the\n'
              '  terminal program this runs in. Also check that the Wi-Fi network lets its\n'
              '  devices talk to each other (no "client isolation").', file=sys.stderr)
    failures = board_client.run_all(host, int(http_port), int(https_port), certs_dir)
    print(f'--- {failures} failure(s) ---\n', flush=True)
    try:
        board_client.Http(host, int(http_port)).ask('GET', f'/done?ok={0 if failures else 1}')
    except OSError as e:
        print(f'ERROR: could not report to the board: {e}', file=sys.stderr)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument('port')
    ap.add_argument('--port', dest='tcp_port', type=int, default=7777)
    ap.add_argument('--timeout', type=float, default=420)
    args = ap.parse_args()

    host = echo_server.local_ip()
    if host.startswith('127.'):
        print('ERROR: this computer has no network address. Is it on the Wi-Fi?', file=sys.stderr)
        return 2
    certs_dir = make_certs.ensure(host=host)
    try:
        echo_server.start(args.tcp_port, be_quiet=True)
        test_server.start(args.tcp_port + WEB_OFFSET, certs_dir, be_quiet=True)
        # These two need Python packages that ESP-IDF's environment cannot
        # hold, so they run as programs of their own (see tools/kit_env.py).
        kit_env.start_server('h2_server.py', args.tcp_port + H2_OFFSET, certs_dir)
        kit_env.start_server('grpc_server.py', args.tcp_port + GRPC_OFFSET, certs_dir)
    except OSError as e:
        print(f'ERROR: cannot start the test servers on ports {args.tcp_port} to '
              f'{args.tcp_port + LAST_OFFSET}: {e}', file=sys.stderr)
        return 2
    print(f'Test servers on {host} ports {args.tcp_port} to {args.tcp_port + LAST_OFFSET}. '
          'The board must be on the same network.')

    commands = [f'set test.host {host}', f'set test.port {args.tcp_port}']
    with serial.Serial(args.port, 115200, timeout=0.2) as ser:
        ok, session = board_setup.run_setup(ser, commands, None, 60)
        if not ok:
            return 2
        buf = session.buf[session.pos:]
        deadline = time.time() + args.timeout
        checked = False
        while time.time() < deadline:
            pos = buf.find(MARKER)
            if pos >= 0 and b'\n' in buf[pos:]:
                return 0 if buf[pos + len(MARKER):].startswith(b'PASS') else 1
            pos = buf.find(SERVER_READY)
            if not checked and pos >= 0 and b'\n' in buf[pos:]:
                checked = True
                check_board_server(buf[pos + len(SERVER_READY):].split(b'\n')[0].decode(), certs_dir)
            chunk = ser.read(4096)
            if chunk:
                sys.stdout.write(chunk.decode(errors='backslashreplace'))
                sys.stdout.flush()
                buf += chunk

    print(f'\nERROR: no test result within {args.timeout:.0f} s (crash or hang?)', file=sys.stderr)
    return 2


if __name__ == '__main__':
    sys.exit(main())
