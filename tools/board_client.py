#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""Check the HTTP and WebSocket server running on the board, from this computer.

Usage: board_client.py BOARD_ADDRESS [--http 8080] [--https 8443]

The board must be running the server of the integration tests
(app_tests/integration/main/test_net_server_live.c). ./run.sh integration
runs these checks by itself; this command repeats them by hand.

Over https:// and wss:// the board's certificate (certs/board.pem, name
esp32.test) is checked against the root certificate certs/root_ca.pem.
"""
import argparse
import base64
import hashlib
import http.client
import os
import socket
import ssl
import struct
import sys
import threading

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import make_certs                           # noqa: E402
from test_server import WS_GUID, pattern    # noqa: E402

TIMEOUT = 15
SLOW_WAIT = 14      # longer than the board server's timeout_ms in the integration test (10 s)


def tls_context(certs_dir):
    return ssl.create_default_context(cafile=os.path.join(certs_dir, 'root_ca.pem'))


def connect(host, port, context=None):
    sock = socket.create_connection((host, port), timeout=TIMEOUT)
    if context is not None:
        sock = context.wrap_socket(sock, server_hostname=make_certs.BOARD_NAME)
    return sock


class Http(http.client.HTTPConnection):
    """One connection to the board, plain or TLS."""

    def __init__(self, host, port, context=None):
        super().__init__(host, port, timeout=TIMEOUT)
        self._context = context

    def connect(self):
        self.sock = connect(self.host, self.port, self._context)

    def ask(self, method, path, body=None, headers=None):
        self.request(method, path, body=body, headers=headers or {})
        resp = self.getresponse()
        return resp.status, resp.read(), resp


class WebSocket:
    """A minimal WebSocket client."""

    def __init__(self, host, port, path='/ws', context=None):
        self.sock = connect(host, port, context)
        key = base64.b64encode(os.urandom(16)).decode()
        self.sock.sendall((f'GET {path} HTTP/1.1\r\nHost: {host}:{port}\r\nUpgrade: websocket\r\n'
                           f'Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\n'
                           'Sec-WebSocket-Version: 13\r\n\r\n').encode())
        self.f = self.sock.makefile('rb')
        status = self.f.readline()
        headers = {}
        while True:
            line = self.f.readline()
            if line in (b'\r\n', b''):
                break
            name, _, value = line.decode().partition(':')
            headers[name.strip().lower()] = value.strip()
        expected = base64.b64encode(hashlib.sha1((key + WS_GUID).encode()).digest()).decode()
        if b' 101 ' not in status or headers.get('sec-websocket-accept') != expected:
            raise AssertionError(f'bad handshake reply: {status!r} {headers}')

    def send(self, opcode, payload=b'', fin=True):
        mask = os.urandom(4)
        head = bytes([(0x80 if fin else 0) | opcode])
        if len(payload) < 126:
            head += bytes([0x80 | len(payload)])
        elif len(payload) <= 0xFFFF:
            head += bytes([0x80 | 126]) + struct.pack('>H', len(payload))
        else:
            head += bytes([0x80 | 127]) + struct.pack('>Q', len(payload))
        self.sock.sendall(head + mask + bytes(b ^ mask[i & 3] for i, b in enumerate(payload)))

    def frame(self):
        head = self.f.read(2)
        if len(head) < 2:
            raise EOFError('the board closed the connection')
        if head[1] & 0x80:
            raise AssertionError('the board sent a masked frame')
        size = head[1] & 0x7F
        if size == 126:
            size = struct.unpack('>H', self.f.read(2))[0]
        elif size == 127:
            size = struct.unpack('>Q', self.f.read(8))[0]
        return bool(head[0] & 0x80), head[0] & 0x0F, self.f.read(size)

    def message(self):
        """The next whole data message as (opcode, payload); control frames are skipped."""
        opcode, data = 0, b''
        while True:
            fin, op, payload = self.frame()
            if op >= 0x8:
                continue
            opcode = op or opcode
            data += payload
            if fin:
                return opcode, data

    def close(self):
        self.sock.close()


def same(got, want):
    if got != want:
        raise AssertionError(f'got {got[:60]!r} ({len(got)} bytes), expected {want[:60]!r} ({len(want)} bytes)')


# ---- The checks. Each raises on failure. ----------------------------------

def check_get(host, port, ctx):
    c = Http(host, port, ctx)
    status, body, resp = c.ask('GET', '/')
    same((status, body), (200, b'hello from the board\n'))
    same(resp.getheader('Content-Type'), 'text/plain')


def check_keep_alive(host, port, ctx):
    c = Http(host, port, ctx)
    c.ask('GET', '/')
    first = c.sock
    for i in range(3):
        status, body, _ = c.ask('GET', f'/query?name=n{i}')
        same((status, body), (200, f'n{i}'.encode()))
    if c.sock is not first:
        raise AssertionError('the board closed the connection between requests')


def check_query(host, port, ctx):
    status, body, _ = Http(host, port, ctx).ask('GET', '/query?x=1&name=two%20words+more%21&y=2')
    same((status, body), (200, b'two words more!'))


def check_not_found(host, port, ctx):
    c = Http(host, port, ctx)
    same(c.ask('GET', '/missing')[0], 404)
    same(c.ask('POST', '/query', body=b'x')[0], 405)
    same(c.ask('GET', '/silent')[0], 500)
    same(c.ask('GET', '/')[0], 200)     # the connection survived the errors


def check_head(host, port, ctx):
    status, body, resp = Http(host, port, ctx).ask('HEAD', '/')
    same((status, body, resp.getheader('Content-Length')), (200, b'', '21'))


def check_head_stream(host, port, ctx):
    """HEAD on a reply sent in chunks: headers only, and the connection stays in step."""
    c = Http(host, port, ctx)
    status, body, _ = c.ask('HEAD', '/stream?n=3')
    same((status, body), (200, b''))
    status, body, _ = c.ask('GET', '/')
    same(status, 200)
    same(len(body), 21)


def check_slow_request(host, port, ctx):
    """Half a request and then silence: the board answers 408 and closes."""
    s = connect(host, port, ctx)
    s.sendall(b'GET / HTTP/1.1\r\nHost: board\r\n')
    s.settimeout(SLOW_WAIT)
    same(s.makefile('rb').readline().split()[1], b'408')
    s.close()


def check_header(host, port, ctx):
    status, body, _ = Http(host, port, ctx).ask('GET', '/token', headers={'X-Token': 'secret-123'})
    same((status, body), (200, b'secret-123'))


def check_echo(host, port, ctx):
    c = Http(host, port, ctx)
    for size in (0, 1, 1000, 20000):
        data = pattern(size)
        status, body, _ = c.ask('POST', '/echo', body=data)
        same((status, body), (200, data))


def check_sum(host, port, ctx):
    data = pattern(50000)
    status, body, _ = Http(host, port, ctx).ask('POST', '/sum', body=data)
    same((status, body), (200, f'len={len(data)} sum={sum(data)}'.encode()))


def check_chunked(host, port, ctx):
    status, body, resp = Http(host, port, ctx).ask('GET', '/stream?n=200')
    same(resp.getheader('Transfer-Encoding'), 'chunked')
    same((status, body), (200, ''.join(f'line {i}\n' for i in range(200)).encode()))


def check_expect_continue(host, port, ctx):
    s = connect(host, port, ctx)
    s.sendall(b'POST /echo HTTP/1.1\r\nHost: board\r\nContent-Length: 5\r\nExpect: 100-continue\r\n\r\n')
    f = s.makefile('rb')
    same(f.readline().split()[1], b'100')
    f.readline()
    s.sendall(b'hello')
    same(f.readline().split()[1], b'200')
    s.close()


def check_bad_request(host, port, ctx):
    s = connect(host, port, ctx)
    s.sendall(b'this is not http\r\n\r\n')
    same(s.makefile('rb').readline().split()[1], b'400')
    s.close()
    s = connect(host, port, ctx)
    s.sendall(b'GET / HTTP/1.1\r\nX-Long: ' + b'a' * 3000 + b'\r\n\r\n')
    same(s.makefile('rb').readline().split()[1], b'431')
    s.close()


def check_ws_echo(host, port, ctx):
    ws = WebSocket(host, port, context=ctx)
    ws.send(0x1, 'hello board, grüße'.encode())
    same(ws.message(), (0x1, 'hello board, grüße'.encode()))
    for size in (0, 1, 125, 126, 127, 1000, 65535, 65536, 70000):
        data = pattern(size)
        ws.send(0x2, data)
        same(ws.message(), (0x2, data))
    ws.close()


def check_ws_fragments(host, port, ctx):
    ws = WebSocket(host, port, context=ctx)
    ws.send(0x2, b'one ', fin=False)
    ws.send(0x9, b'between')            # a ping in the middle of a message
    ws.send(0x0, b'two ', fin=False)
    ws.send(0x0, b'three')
    fin, op, payload = ws.frame()
    while op != 0xA:                    # echoed pieces may come first
        fin, op, payload = ws.frame()
    same(payload, b'between')
    ws.send(0x1, b'after')
    opcode, data = ws.message()
    while data != b'after':
        opcode, data = ws.message()
    ws.close()


def check_ws_fragment_data(host, port, ctx):
    ws = WebSocket(host, port, context=ctx)
    ws.send(0x2, pattern(3000), fin=False)
    ws.send(0x0, pattern(3000, 3000), fin=False)
    ws.send(0x0, pattern(10, 6000))
    same(ws.message(), (0x2, pattern(6010)))
    ws.close()


def check_ws_close(host, port, ctx):
    ws = WebSocket(host, port, context=ctx)
    ws.send(0x8, struct.pack('>H', 1000))
    fin, op, payload = ws.frame()
    same((op, payload), (0x8, struct.pack('>H', 1000)))
    ws.close()


def check_ws_unmasked_refused(host, port, ctx):
    ws = WebSocket(host, port, context=ctx)
    ws.sock.sendall(b'\x81\x02hi')      # a client must mask; this frame does not
    fin, op, payload = ws.frame()
    same((op, payload), (0x8, struct.pack('>H', 1002)))
    ws.close()


def check_ws_not_upgrade(host, port, ctx):
    same(Http(host, port, ctx).ask('GET', '/ws')[0], 400)


def check_parallel(host, port, ctx):
    """Three WebSockets held open at once, used in turn, and a plain request beside them."""
    sockets = [WebSocket(host, port, context=ctx) for _ in range(3)]
    for round_no in range(3):
        for i, ws in enumerate(sockets):
            text = f'socket {i} round {round_no}'.encode()
            ws.send(0x1, text)
            same(ws.message(), (0x1, text))
    same(Http(host, port, ctx).ask('GET', '/')[0], 200)
    for ws in sockets:
        ws.close()


def check_many_requests(host, port, ctx):
    errors = []

    def worker(n):
        try:
            c = Http(host, port, ctx)
            for i in range(10):
                same(c.ask('GET', f'/query?name=w{n}r{i}')[1], f'w{n}r{i}'.encode())
        except Exception as e:      # noqa: BLE001
            errors.append(e)

    threads = [threading.Thread(target=worker, args=(n,)) for n in range(6)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    if errors:
        raise errors[0]


CHECKS = [check_get, check_keep_alive, check_query, check_not_found, check_head, check_head_stream,
          check_slow_request, check_header,
          check_echo, check_sum, check_chunked, check_expect_continue, check_bad_request,
          check_ws_echo, check_ws_fragments, check_ws_fragment_data, check_ws_close,
          check_ws_unmasked_refused, check_ws_not_upgrade, check_parallel, check_many_requests]
TLS_CHECKS = [check_get, check_keep_alive, check_echo, check_chunked, check_ws_echo, check_ws_close,
              check_parallel]


def run_all(host, http_port, https_port, certs_dir=make_certs.DEFAULT_DIR, say=print):
    """Run every check. Returns the number of failures."""
    failures = 0
    plans = [('http', http_port, None, CHECKS)]
    if https_port:
        plans.append(('https', https_port, tls_context(certs_dir), TLS_CHECKS))
    for scheme, port, ctx, checks in plans:
        for check in checks:
            name = f'{scheme}: {check.__name__[6:].replace("_", " ")}'
            try:
                check(host, port, ctx)
                say(f'  ok    {name}')
            except Exception as e:      # noqa: BLE001
                failures += 1
                say(f'  FAIL  {name}: {type(e).__name__}: {e}')
    return failures


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('host')
    ap.add_argument('--http', type=int, default=8080)
    ap.add_argument('--https', type=int, default=8443)
    args = ap.parse_args()
    failures = run_all(args.host, args.http, args.https)
    print(f'{failures} failure(s)')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
