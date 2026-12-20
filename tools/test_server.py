#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""HTTP, HTTPS, WebSocket (ws:// and wss://) test servers for the board.

Usage: test_server.py [--port 7781]

  PORT    http:// and ws://
  PORT+1  https:// and wss://, with a good certificate (certs/server.pem)
  PORT+2  https://, certificate signed by a root the board does not trust
  PORT+3  https://, certificate for another host
  PORT+4  https://, certificate expired
  PORT+9  the same as PORT+1, but what the server sends arrives in pieces of
          1 to 7 bytes, each in a packet of its own
  PORT+10 the same as PORT+1, but the server's certificate arrives in two TLS
          records
  PORT+11 refuses every TLS handshake with the alert "no application protocol",
          as nginx does when a client asks for HTTP/2 where there is none
  PORT+12 the same as PORT+1, but a warning ("unrecognized name") arrives
          directly before the server's certificate
  PORT+13 https://, with a good certificate, but the server knows only cipher
          suites with CBC (TLS 1.2)
  PORT+14 the same as PORT+1, but one bit is wrong in the first record of data
          that the server sends (TLS 1.2 connections only)
  PORT+15 the same damage on a connection to PORT+13

HTTP addresses:
  GET  /hello             a short text, with the header "X-Test: yes"
  GET  /count             how many requests this connection has served;
                          with ?close=1 the server then drops the connection
  POST /echo              the request body, sent back
  POST /sum               "len=N sum=S" for the request body (S: sum of its bytes)
  GET  /big?size=N        N pattern bytes (byte i is (i*7 + i//256) mod 256)
  GET  /chunked           a body in three chunks, with a chunk extension and a trailer
  GET  /big-chunked?size=N  N pattern bytes in chunks of 1000
  GET  /until-close       HTTP/1.0 style: no length, the body ends with the connection
  GET  /status?code=N     a reply with status N
  GET  /redirect          302 with "Location: /hello"
  GET  /headers           the request's headers, one "name=value" per line
  GET  /continue-first    "100 Continue", then the real reply
  GET  /slow              answers after 5 s

WebSocket at /ws: every message is echoed with its type, except a few texts
that ask for something else; tools/ws_session.py lists them.
"""
import argparse
import base64
import hashlib
import os
import socket
import ssl
import sys
import threading
import time
from urllib.parse import parse_qs, urlsplit

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import echo_server      # noqa: E402
import make_certs       # noqa: E402
import ws_session       # noqa: E402
from ws_session import pattern      # noqa: E402

WS_GUID = '258EAFA5-E914-47DA-95CA-C5AB0DC85B11'
# OpenSSL's names. The one with SHA-384 first: its records are the longest.
CBC_ONLY = 'ECDHE-ECDSA-AES256-SHA384:ECDHE-ECDSA-AES128-SHA256'
# Port offset, certificate, cipher suites (None: what Python offers).
TLS_PORTS = ((1, 'server', None), (2, 'wrong_issuer', None), (3, 'wrong_host', None), (4, 'expired', None),
             (13, 'server', CBC_ONLY))

quiet = False


def log(text):
    if not quiet:
        print(text, flush=True)


# ---- HTTP -----------------------------------------------------------------

def read_head(f):
    """Returns (method, target, headers) or None when the client has gone."""
    line = f.readline(8192)
    if not line or not line.endswith(b'\n'):
        return None
    parts = line.decode('latin-1').split()
    if len(parts) != 3:
        return None
    headers = {}
    while True:
        line = f.readline(8192)
        if not line:
            return None
        if line in (b'\r\n', b'\n'):
            return parts[0], parts[1], headers
        name, _, value = line.decode('latin-1').partition(':')
        headers[name.strip().lower()] = value.strip()


def reply(conn, status, body=b'', headers=(), content_type='text/plain', head_only=False):
    if isinstance(body, str):
        body = body.encode()
    lines = [f'HTTP/1.1 {status} Test', f'Content-Type: {content_type}', f'Content-Length: {len(body)}']
    lines += list(headers)
    conn.sendall(('\r\n'.join(lines) + '\r\n\r\n').encode() + (b'' if head_only else body))


def chunked(conn, pieces, extension='', trailer=''):
    conn.sendall(b'HTTP/1.1 200 Test\r\nContent-Type: text/plain\r\nTransfer-Encoding: chunked\r\n\r\n')
    for piece in pieces:
        conn.sendall(f'{len(piece):x}{extension}\r\n'.encode() + piece + b'\r\n')
    conn.sendall(b'0\r\n' + trailer.encode() + b'\r\n')


def handle(conn, peer, tls_context=None):
    try:
        if tls_context is not None:
            conn = tls_context.wrap_socket(conn, server_side=True)
        conn.settimeout(30)
        f = conn.makefile('rb')
        served = 0
        while True:
            head = read_head(f)
            if head is None:
                return
            method, target, headers = head
            body = f.read(int(headers.get('content-length', '0')))
            url = urlsplit(target)
            query = {k: v[0] for k, v in parse_qs(url.query).items()}
            path = url.path
            served += 1
            head_only = method == 'HEAD'
            log(f'{method} {target} from {peer[0]}')

            if path == '/ws' and headers.get('upgrade', '').lower() == 'websocket':
                websocket(conn, f, headers)
                return
            if path == '/hello':
                reply(conn, 200, 'hello from the test server\n', ['X-Test: yes'], head_only=head_only)
            elif path == '/count':
                reply(conn, 200, str(served))
                if 'close' in query:
                    return
            elif path == '/echo' and method == 'POST':
                reply(conn, 200, body, content_type=headers.get('content-type', 'application/octet-stream'))
            elif path == '/sum' and method == 'POST':
                reply(conn, 200, f'len={len(body)} sum={sum(body)}')
            elif path == '/big':
                reply(conn, 200, pattern(int(query.get('size', '1000'))), content_type='application/octet-stream')
            elif path == '/chunked':
                chunked(conn, [b'chunk one, ', b'chunk two, ', b'chunk three'], ';note=1', 'X-Trailer: yes\r\n')
            elif path == '/big-chunked':
                data = pattern(int(query.get('size', '1000')))
                chunked(conn, [data[i:i + 1000] for i in range(0, len(data), 1000)])
            elif path == '/until-close':
                conn.sendall(b'HTTP/1.0 200 Test\r\nContent-Type: text/plain\r\n\r\n'
                             b'the body ends when the connection closes')
                return
            elif path == '/status':
                code = int(query.get('code', '404'))
                reply(conn, code, b'' if code in (204, 304) else f'status {code}')
            elif path == '/redirect':
                reply(conn, 302, '', ['Location: /hello'])
            elif path == '/headers':
                reply(conn, 200, ''.join(f'{k}={v}\n' for k, v in sorted(headers.items())))
            elif path == '/continue-first':
                conn.sendall(b'HTTP/1.1 100 Continue\r\n\r\n')
                reply(conn, 200, 'after the continue')
            elif path == '/slow':
                time.sleep(5)
                reply(conn, 200, 'late')
            else:
                reply(conn, 404, 'nothing here\n')
    except (OSError, ValueError, ssl.SSLError) as e:
        log(f'connection from {peer[0]} ended: {e}')
    finally:
        try:
            conn.close()
        except OSError:
            pass


# ---- WebSocket ------------------------------------------------------------

def websocket(conn, f, headers):
    key = headers.get('sec-websocket-key', '')
    accept = base64.b64encode(hashlib.sha1((key + WS_GUID).encode()).digest()).decode()
    protocol = headers.get('sec-websocket-protocol', '').split(',')[0].strip()
    lines = ['HTTP/1.1 101 Switching Protocols', 'Upgrade: websocket', 'Connection: Upgrade',
             f'Sec-WebSocket-Accept: {accept}']
    if protocol:
        lines.append(f'Sec-WebSocket-Protocol: {protocol}')
    conn.sendall(('\r\n'.join(lines) + '\r\n\r\n').encode())

    ws_session.run(f.read, conn.sendall, protocol, log)


# ---- What the server sends, cut up -----------------------------------------

def small_packets():
    """Pieces of 1 to 7 bytes. So the headers of TLS records arrive in parts."""
    count = 0

    def cut(data):
        nonlocal count
        while data:
            size = 1 + count % 7
            yield data[:size]
            time.sleep(0.002)
            data = data[size:]
            count += 1
    return cut


def two_records():
    """Each longer handshake message in two TLS records, the first with 50
    bytes. TLS allows that; the handshake itself is not changed."""
    have, encrypted = b'', False

    def cut(data):
        nonlocal have, encrypted
        have += data
        while len(have) >= 5 and len(have) >= 5 + int.from_bytes(have[3:5], 'big'):
            end = 5 + int.from_bytes(have[3:5], 'big')
            head, body, have = have[:3], have[5:end], have[end:]
            encrypted = encrypted or head[0] == 20      # after ChangeCipherSpec a record cannot be cut
            first = 50 if head[0] == 22 and not encrypted and len(body) > 200 else len(body)
            for part in (body[:first], body[first:]):
                if part:
                    yield head + len(part).to_bytes(2, 'big') + part
    return cut


def whole_records():
    """Returns a function that takes the bytes as they come and gives the TLS
    records that are complete: 5 bytes of header (type, version, length) and
    the content."""
    have = b''

    def records(data):
        nonlocal have
        have += data
        while len(have) >= 5 and len(have) >= 5 + int.from_bytes(have[3:5], 'big'):
            end = 5 + int.from_bytes(have[3:5], 'big')
            record, have = have[:end], have[end:]
            yield record
    return records


def warning_first():
    """A record of type 21 (alert) with the two bytes "warning" and 112
    ("unrecognized name") in front of the server's certificate, both in one
    packet. Some servers send this warning early in a handshake when they do
    not know the host name asked for; a client reads on. The handshake itself
    is not changed. Only TLS 1.2 shows the certificate openly; a TLS 1.3
    connection passes unchanged."""
    records, encrypted = whole_records(), False

    def cut(data):
        nonlocal encrypted
        for record in records(data):
            encrypted = encrypted or record[0] == 20    # ChangeCipherSpec
            if record[0] == 22 and not encrypted and record[5:6] == b'\x0b':      # the message "certificate"
                record = bytes([21]) + record[1:3] + bytes([0, 2, 1, 112]) + record
            yield record
    return cut


def damaged_record():
    """One bit changed in the first record of data that the server sends: in
    its last byte, which belongs to the checksum of the record. In TLS 1.2
    that is the first record of type 23 after the server's ChangeCipherSpec
    (type 20) and Finished (type 22). A TLS 1.3 handshake has no record of
    type 22 after type 20, so such a connection passes unchanged."""
    records, seen = whole_records(), 0

    def cut(data):
        nonlocal seen
        for record in records(data):
            if (seen, record[0]) in ((0, 20), (1, 22)):
                seen += 1
            elif seen == 2 and record[0] == 23 and len(record) > 5:
                record = record[:-1] + bytes([record[-1] ^ 1])
                seen = 3
            yield record
    return cut


# PORT+5 to PORT+8 belong to h2_server.py and grpc_server.py.
# Port offset, port offset of the server behind it, what is done to its bytes.
RELAYS = ((9, 1, small_packets), (10, 1, two_records), (12, 1, warning_first), (14, 1, damaged_record),
          (15, 13, damaged_record))


def relay(conn, peer, port, cut):
    """Pass everything on to the server on port, and what it answers back in
    the pieces that cut() makes of it, each sent at once."""
    server = socket.create_connection(('127.0.0.1', port))
    conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    def upstream():
        try:
            while data := conn.recv(4096):
                server.sendall(data)
            server.shutdown(socket.SHUT_WR)
        except OSError:
            pass

    threading.Thread(target=upstream, daemon=True).start()
    try:
        while data := server.recv(4096):
            for piece in cut(data):
                conn.sendall(piece)
    except OSError as e:
        log(f'relayed connection from {peer[0]} ended: {e}')
    finally:
        conn.close()
        server.close()


REFUSING = 11       # the port offset
LAST = 15           # the highest port offset in use


def refuse_protocol(conn):
    """Take in the client's first TLS record and answer with one of type 21
    (alert) that holds two bytes, "fatal" and 120."""
    with conn, conn.makefile('rb') as f:
        head = f.read(5)
        f.read(int.from_bytes(head[3:5], 'big'))
        conn.sendall(bytes([21, 3, 3, 0, 2, 2, 120]))
        f.read()        # until the client has closed


# ---- Start ----------------------------------------------------------------

def start(port, certs_dir, be_quiet=False):
    """Start every server in background threads. Raises OSError if a port is taken."""
    global quiet
    quiet = be_quiet
    srv = echo_server.tcp_listener(port)
    threading.Thread(target=echo_server.serve, args=(srv, handle), daemon=True).start()
    for offset, stem, suites in TLS_PORTS:
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(os.path.join(certs_dir, stem + '.pem'), os.path.join(certs_dir, stem + '.key'))
        if suites is not None:
            # The list is for TLS 1.2. TLS 1.3 has cipher suites of its own, none with CBC.
            context.maximum_version = ssl.TLSVersion.TLSv1_2
            context.set_ciphers(suites)
        srv = echo_server.tcp_listener(port + offset)
        threading.Thread(target=echo_server.serve,
                         args=(srv, lambda c, p, ctx=context: handle(c, p, ctx)), daemon=True).start()
    for offset, behind, cut in RELAYS:
        srv = echo_server.tcp_listener(port + offset)
        threading.Thread(target=echo_server.serve,
                         args=(srv, lambda c, p, behind=behind, cut=cut: relay(c, p, port + behind, cut())),
                         daemon=True).start()
    srv = echo_server.tcp_listener(port + REFUSING)
    threading.Thread(target=echo_server.serve, args=(srv, lambda c, p: refuse_protocol(c)), daemon=True).start()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--port', type=int, default=7781)
    args = ap.parse_args()
    host = echo_server.local_ip()
    certs_dir = make_certs.ensure(host=host)
    try:
        start(args.port, certs_dir)
    except OSError as e:
        print(f'ERROR: cannot listen on ports {args.port} to {args.port + 4}, '
              f'{args.port + 9} to {args.port + LAST}: {e}', file=sys.stderr)
        return 1
    print(f'http://{host}:{args.port}  https://{host}:{args.port + 1}  (ws:// and wss:// at /ws). '
          'Ctrl+C stops it.', flush=True)
    try:
        threading.Event().wait()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == '__main__':
    sys.exit(main())
