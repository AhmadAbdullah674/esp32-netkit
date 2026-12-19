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

WebSocket at /ws: every message is echoed with its type, except these texts:
  ping-me     the server sends a ping "abc"; after the matching pong, the text "pong-ok"
  fragments   the server sends "fragmented" as three fragments with a ping in between
  big:N       the server sends N pattern bytes as one binary message
  empty       the server sends an empty binary message
  proto       the server sends the subprotocol agreed in the handshake
  close-me    the server closes with code 4001
  drop        the server cuts the connection without a goodbye
Frames from the client must be masked, as the protocol demands.
"""
import argparse
import base64
import hashlib
import os
import socket
import ssl
import struct
import sys
import threading
import time
from urllib.parse import parse_qs, urlsplit

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import echo_server      # noqa: E402
import make_certs       # noqa: E402

WS_GUID = '258EAFA5-E914-47DA-95CA-C5AB0DC85B11'
TLS_PORTS = ((1, 'server'), (2, 'wrong_issuer'), (3, 'wrong_host'), (4, 'expired'))

quiet = False


def log(text):
    if not quiet:
        print(text, flush=True)


def pattern(size, start=0):
    return bytes((i * 7 + (i >> 8)) & 0xFF for i in range(start, start + size))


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

def ws_frame(opcode, payload=b'', fin=True):
    head = bytes([(0x80 if fin else 0) | opcode])
    if len(payload) < 126:
        head += bytes([len(payload)])
    elif len(payload) <= 0xFFFF:
        head += bytes([126]) + struct.pack('>H', len(payload))
    else:
        head += bytes([127]) + struct.pack('>Q', len(payload))
    return head + payload


def ws_read_frame(f):
    """Returns (fin, opcode, payload). Raises ValueError on a protocol error."""
    head = f.read(2)
    if len(head) < 2:
        raise EOFError
    fin, opcode, size = bool(head[0] & 0x80), head[0] & 0x0F, head[1] & 0x7F
    if head[0] & 0x70:
        raise ValueError('reserved bits set')
    if not head[1] & 0x80:
        raise ValueError('client frame is not masked')
    if size == 126:
        size = struct.unpack('>H', f.read(2))[0]
    elif size == 127:
        size = struct.unpack('>Q', f.read(8))[0]
    mask = f.read(4)
    data = f.read(size)
    if len(data) < size:
        raise EOFError
    return fin, opcode, bytes(b ^ mask[i & 3] for i, b in enumerate(data))


def websocket(conn, f, headers):
    key = headers.get('sec-websocket-key', '')
    accept = base64.b64encode(hashlib.sha1((key + WS_GUID).encode()).digest()).decode()
    protocol = headers.get('sec-websocket-protocol', '').split(',')[0].strip()
    lines = ['HTTP/1.1 101 Switching Protocols', 'Upgrade: websocket', 'Connection: Upgrade',
             f'Sec-WebSocket-Accept: {accept}']
    if protocol:
        lines.append(f'Sec-WebSocket-Protocol: {protocol}')
    conn.sendall(('\r\n'.join(lines) + '\r\n\r\n').encode())

    message, message_type = b'', 0
    try:
        while True:
            fin, opcode, data = ws_read_frame(f)
            if opcode == 0x8:                                   # close: answer and end
                conn.sendall(ws_frame(0x8, data[:2]))
                return
            if opcode == 0x9:                                   # ping
                conn.sendall(ws_frame(0xA, data))
                continue
            if opcode == 0xA:                                   # pong
                if data == b'abc':
                    conn.sendall(ws_frame(0x1, b'pong-ok'))
                continue
            if opcode in (0x1, 0x2):
                message, message_type = data, opcode
            elif opcode == 0x0:
                message += data
            else:
                raise ValueError(f'unknown opcode {opcode}')
            if not fin:
                continue

            text = message.decode(errors='replace') if message_type == 0x1 else None
            if text == 'ping-me':
                conn.sendall(ws_frame(0x9, b'abc'))
            elif text == 'fragments':
                conn.sendall(ws_frame(0x1, b'frag', fin=False) + ws_frame(0x9, b'mid') +
                             ws_frame(0x0, b'men', fin=False) + ws_frame(0x0, b'ted'))
            elif text is not None and text.startswith('big:'):
                conn.sendall(ws_frame(0x2, pattern(int(text[4:]))))
            elif text == 'empty':
                conn.sendall(ws_frame(0x2))
            elif text == 'proto':
                conn.sendall(ws_frame(0x1, protocol.encode()))
            elif text == 'close-me':
                conn.sendall(ws_frame(0x8, struct.pack('>H', 4001)))
            elif text == 'drop':
                return
            else:
                conn.sendall(ws_frame(message_type, message))
    except EOFError:
        pass
    except ValueError as e:
        log(f'websocket protocol error: {e}')
        conn.sendall(ws_frame(0x8, struct.pack('>H', 1002)))


# ---- Start ----------------------------------------------------------------

def start(port, certs_dir, be_quiet=False):
    """Start every server in background threads. Raises OSError if a port is taken."""
    global quiet
    quiet = be_quiet
    srv = echo_server.tcp_listener(port)
    threading.Thread(target=echo_server.serve, args=(srv, handle), daemon=True).start()
    for offset, stem in TLS_PORTS:
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(os.path.join(certs_dir, stem + '.pem'), os.path.join(certs_dir, stem + '.key'))
        srv = echo_server.tcp_listener(port + offset)
        threading.Thread(target=echo_server.serve,
                         args=(srv, lambda c, p, ctx=context: handle(c, p, ctx)), daemon=True).start()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--port', type=int, default=7781)
    args = ap.parse_args()
    host = echo_server.local_ip()
    certs_dir = make_certs.ensure(host=host)
    try:
        start(args.port, certs_dir)
    except OSError as e:
        print(f'ERROR: cannot listen on ports {args.port} to {args.port + 4}: {e}', file=sys.stderr)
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
