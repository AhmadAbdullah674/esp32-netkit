#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""HTTP/2 test server for the board.

Usage: h2_server.py [--port 7786] [--certs DIR] [--quiet]

  PORT    https://  HTTP/2 over TLS (ALPN "h2"), certificate certs/server.pem
  PORT+1  http://   HTTP/2 without TLS, from the first byte ("prior knowledge")

Needs the Python package h2, which setup.sh installs into .tools/kit_env:
start it with  ./run.sh <app> h2-server  (that also makes the certificates).

Addresses:
  GET  /hello             a short text, with the header "x-test: yes"
  GET  /count             how many requests this connection has served
  POST /echo              the request body, sent back
  POST /sum               "len=N sum=S" for the request body (S: sum of its bytes)
  GET  /big?size=N        N pattern bytes (byte i is (i*7 + i//256) mod 256)
  GET  /status?code=N     a reply with status N
  GET  /headers           the request's headers, one "name=value" per line
  GET  /trailers          a body, then the trailers "x-trailer: yes" and "x-length: N"
  GET  /many-headers?n=N  a reply with N headers "x-h-<i>: value-<i>"
  GET  /info-first        an interim reply (103), then the real one
  GET  /slow?ms=N         answers after N ms (default 5000); other requests are served meanwhile
  GET  /goaway            answers, then says goodbye (GOAWAY) and closes the connection
  GET  /reset?code=N      resets the stream with HTTP/2 error code N (default 7, REFUSED_STREAM)
  POST /early             answers at once, without reading the request body

WebSockets over HTTP/2 (RFC 8441: method CONNECT with ":protocol: websocket"),
any number of them on one connection:
  /ws                     every message is echoed; tools/ws_session.py lists the
                          texts that ask for something else
  /ws?limit=N             the same, and from now on the server allows N streams
                          at a time on this connection
  /ws-reset               accepted, then the stream is reset
  /ws-hangup              accepted, then the server closes the whole connection
  /ws-deaf                accepted, but nothing is read: after 64 KB the client has to wait
  /ws-goaway              like /ws, but first the server says that it takes no new streams
                          (GOAWAY); it goes on with those it has and stays connected
  /ws-refused?size=N      refused with status 403 and a body of N bytes
"""
import argparse
import os
import select
import socket
import ssl
import sys
import threading
from urllib.parse import parse_qs, urlsplit

import h2.config
import h2.connection
import h2.events
import h2.exceptions
import h2.settings
from hyperframe.frame import GoAwayFrame

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import echo_server      # noqa: E402
import kit_env          # noqa: E402
import ws_session       # noqa: E402
from ws_session import pattern      # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

quiet = False


def log(text):
    if not quiet:
        print(text, flush=True)


class WebSocketStream:
    """The stream of one WebSocket, as ws_session.run() wants it: read() and
    send(), which wait. The session runs in a thread of its own."""

    def __init__(self, connection, stream_id):
        self.connection = connection
        self.stream_id = stream_id
        self.received = bytearray()
        self.deaf = False       # nothing is ever read
        self.ended = False      # the client has ended its side
        self.gone = False       # the stream was reset, or the connection has ended

    def read(self, size):
        data = b''
        with self.connection.changed:
            while len(data) < size and not self.gone:
                if self.received:
                    part = bytes(self.received[:size - len(data)])
                    del self.received[:len(part)]
                    data += part
                    # Only now may the client send that much more.
                    self.connection.conn.acknowledge_received_data(len(part), self.stream_id)
                    self.connection.flush()
                elif self.ended:
                    break
                else:
                    self.connection.changed.wait()
        return data

    def send(self, data):
        conn = self.connection.conn
        with self.connection.changed:
            while data:
                if self.gone:
                    raise OSError('the stream has ended')
                n = min(conn.local_flow_control_window(self.stream_id), conn.max_outbound_frame_size, len(data))
                if n <= 0:
                    self.connection.changed.wait()
                    continue
                conn.send_data(self.stream_id, data[:n])
                data = data[n:]
                self.connection.flush()

    def serve(self, protocol):
        try:
            ws_session.run(self.read, self.send, protocol, log)
        except (OSError, h2.exceptions.H2Error):
            pass    # the client reset the stream, or went away
        with self.connection.changed:
            if not self.gone:
                try:
                    self.connection.conn.end_stream(self.stream_id)
                except h2.exceptions.H2Error:
                    pass
                self.connection.flush()


class Connection:
    """One client connection. The thread that runs run() does all reading
    and writing of the socket. Delayed replies (/slow) and WebSockets have
    threads of their own: they change the HTTP/2 state with the lock held
    and then wake that thread, which sends."""

    def __init__(self, sock, peer):
        self.sock = sock
        self.peer = peer
        self.lock = threading.Lock()
        self.changed = threading.Condition(self.lock)   # something arrived: for WebSocketStream
        self.wake_read, self.wake_write = os.pipe()
        self.websockets = {}    # stream id -> WebSocketStream
        self.hang_up = False
        self.extra = b''        # frames made here, to send after those of self.conn
        self.conn = h2.connection.H2Connection(
            config=h2.config.H2Configuration(client_side=False, header_encoding='utf-8'))
        self.requests = {}      # stream id -> [headers, bytearray body]
        self.sending = {}       # stream id -> [bytes still to send, trailers or None]
        self.head_only = set()  # stream ids of HEAD requests: answered without a body
        self.served = 0
        self.close_after = False

    def flush(self):
        """Have what the HTTP/2 state wants to send sent, soon."""
        os.write(self.wake_write, b'.')

    def run(self):
        try:
            self.serve()
        finally:
            with self.changed:
                for ws in self.websockets.values():
                    ws.gone = True
                self.changed.notify_all()
                # Threads still running may call flush(): the pipe closes
                # with this object.

    def __del__(self):
        os.close(self.wake_read)
        os.close(self.wake_write)

    def serve(self):
        # Say that WebSockets are welcome (RFC 8441).
        self.conn.local_settings = h2.settings.Settings(
            client=False, initial_values={
                h2.settings.SettingCodes.ENABLE_CONNECT_PROTOCOL: 1,
                h2.settings.SettingCodes.MAX_CONCURRENT_STREAMS: 100,
            })
        with self.lock:
            self.conn.initiate_connection()
        while True:
            with self.lock:
                data = self.conn.data_to_send() + self.extra
                self.extra = b''
                done = self.hang_up or (self.close_after and not self.sending)
            if data:
                self.sock.sendall(data)
            if done:
                return
            # TLS may hold received bytes that the socket no longer shows.
            pending = isinstance(self.sock, ssl.SSLSocket) and self.sock.pending() > 0
            ready = [self.sock] if pending else select.select([self.sock, self.wake_read], [], [])[0]
            if self.wake_read in ready:
                os.read(self.wake_read, 65536)
            if self.sock in ready:
                data = self.sock.recv(65535)
                if not data:
                    return
                with self.changed:
                    for event in self.conn.receive_data(data):
                        self.handle(event)
                    self.changed.notify_all()

    def websocket(self, stream_id, headers):
        """A CONNECT request for the protocol "websocket"."""
        url = urlsplit(headers.get(':path', '/'))
        query = {k: v[0] for k, v in parse_qs(url.query).items()}
        log(f'WebSocket {headers.get(":path")} from {self.peer[0]} (stream {stream_id})')
        if url.path == '/ws-refused':
            self.reply(stream_id, 403, pattern(int(query.get('size', '0'))))
            return
        if url.path not in ('/ws', '/ws-reset', '/ws-hangup', '/ws-deaf', '/ws-goaway'):
            self.reply(stream_id, 404, 'nothing here\n')
            return
        if 'limit' in query:
            self.conn.update_settings({h2.settings.SettingCodes.MAX_CONCURRENT_STREAMS: int(query['limit'])})
        protocol = headers.get('sec-websocket-protocol', '').split(',')[0].strip()
        self.conn.send_headers(stream_id, [(':status', '200'), ('server', 'kit-h2-test')] +
                               ([('sec-websocket-protocol', protocol)] if protocol else []))
        if url.path == '/ws-reset':
            self.conn.reset_stream(stream_id, error_code=2)     # INTERNAL_ERROR
        elif url.path == '/ws-hangup':
            self.hang_up = True
        else:
            if url.path == '/ws-goaway':
                # Not with h2's close_connection(), which ends the streams too.
                self.extra += GoAwayFrame(0, last_stream_id=stream_id).serialize()
            self.websockets[stream_id] = ws = WebSocketStream(self, stream_id)
            ws.deaf = url.path == '/ws-deaf'
            if not ws.deaf:
                threading.Thread(target=ws.serve, args=(protocol,), daemon=True).start()

    def handle(self, event):
        if isinstance(event, h2.events.RequestReceived):
            headers = dict(event.headers)
            if headers.get(':method') == 'CONNECT' and headers.get(':protocol') == 'websocket':
                self.websocket(event.stream_id, headers)
                return
            self.requests[event.stream_id] = [headers, bytearray()]
            if urlsplit(headers.get(':path', '')).path == '/early':
                # The reply does not need the body: answer, and tell the
                # client to stop sending (reset with NO_ERROR).
                self.reply(event.stream_id, 200, b'early reply\n')
                self.conn.reset_stream(event.stream_id, error_code=0)
                del self.requests[event.stream_id]
        elif isinstance(event, h2.events.DataReceived):
            if event.stream_id in self.websockets:
                ws = self.websockets[event.stream_id]
                if ws.deaf:
                    # The stream gets no more room, but the connection does, for the others.
                    if event.flow_controlled_length > 0:
                        self.conn.increment_flow_control_window(event.flow_controlled_length)
                    return
                # Acknowledged when the session reads it, except for padding.
                ws.received += event.data
                padding = event.flow_controlled_length - len(event.data)
                if padding:
                    self.conn.acknowledge_received_data(padding, event.stream_id)
                return
            self.conn.acknowledge_received_data(event.flow_controlled_length, event.stream_id)
            if event.stream_id in self.requests:
                self.requests[event.stream_id][1] += event.data
        elif isinstance(event, h2.events.StreamEnded):
            if event.stream_id in self.websockets:
                self.websockets[event.stream_id].ended = True
            if event.stream_id in self.requests:
                headers, body = self.requests.pop(event.stream_id)
                self.request(event.stream_id, headers, bytes(body))
        elif isinstance(event, h2.events.StreamReset):
            self.requests.pop(event.stream_id, None)
            self.sending.pop(event.stream_id, None)
            if event.stream_id in self.websockets:
                self.websockets.pop(event.stream_id).gone = True
        elif isinstance(event, h2.events.WindowUpdated):
            for stream_id in list(self.sending):
                self.send_more(stream_id)

    def reply(self, stream_id, status, body=b'', headers=(), trailers=None, content_type='text/plain'):
        if isinstance(body, str):
            body = body.encode()
        head = [(':status', str(status)), ('content-type', content_type), ('server', 'kit-h2-test')]
        if status not in (204, 304):
            head.append(('content-length', str(len(body))))
        head += list(headers)
        if stream_id in self.head_only:     # the headers of a GET, and nothing after them
            self.head_only.discard(stream_id)
            body, trailers = b'', None
        done = not body and trailers is None
        self.conn.send_headers(stream_id, head, end_stream=done)
        if not done:
            self.sending[stream_id] = [body, trailers]
            self.send_more(stream_id)

    def send_more(self, stream_id):
        """Send as much of a body as the client's flow-control window allows;
        the rest follows when a WINDOW_UPDATE arrives."""
        body, trailers = self.sending[stream_id]
        while body:
            n = min(self.conn.local_flow_control_window(stream_id), self.conn.max_outbound_frame_size, len(body))
            if n <= 0:
                self.sending[stream_id][0] = body
                return
            self.conn.send_data(stream_id, body[:n], end_stream=(n == len(body) and trailers is None))
            body = body[n:]
        if trailers is not None:
            self.conn.send_headers(stream_id, trailers, end_stream=True)
        del self.sending[stream_id]

    def request(self, stream_id, headers, body):
        url = urlsplit(headers.get(':path', '/'))
        query = {k: v[0] for k, v in parse_qs(url.query).items()}
        method = headers.get(':method', 'GET')
        path = url.path
        self.served += 1
        log(f'{method} {headers.get(":path")} from {self.peer[0]} (stream {stream_id})')
        if method == 'HEAD':
            self.head_only.add(stream_id)
            method = 'GET'

        if path == '/hello':
            self.reply(stream_id, 200, 'hello from the HTTP/2 test server\n', [('x-test', 'yes')])
        elif path == '/count':
            self.reply(stream_id, 200, str(self.served))
        elif path == '/echo' and method == 'POST':
            self.reply(stream_id, 200, body, content_type=headers.get('content-type', 'application/octet-stream'))
        elif path == '/sum' and method == 'POST':
            self.reply(stream_id, 200, f'len={len(body)} sum={sum(body)}')
        elif path == '/big':
            self.reply(stream_id, 200, pattern(int(query.get('size', '1000'))),
                       content_type='application/octet-stream')
        elif path == '/status':
            code = int(query.get('code', '404'))
            self.reply(stream_id, code, b'' if code in (204, 304) else f'status {code}')
        elif path == '/headers':
            self.reply(stream_id, 200, ''.join(f'{k}={v}\n' for k, v in sorted(headers.items())))
        elif path == '/trailers':
            text = b'the body, before the trailers\n'
            self.reply(stream_id, 200, text, trailers=[('x-trailer', 'yes'), ('x-length', str(len(text)))])
        elif path == '/many-headers':
            count = int(query.get('n', '10'))
            self.reply(stream_id, 200, f'{count} headers\n', [(f'x-h-{i}', f'value-{i}') for i in range(count)])
        elif path == '/info-first':
            self.conn.send_headers(stream_id, [(':status', '103'), ('link', '</style.css>; rel=preload')])
            self.reply(stream_id, 200, 'after the interim reply\n')
        elif path == '/slow':
            delay = int(query.get('ms', '5000')) / 1000
            threading.Timer(delay, self.late_reply, args=(stream_id,)).start()
        elif path == '/goaway':
            self.reply(stream_id, 200, 'goodbye\n')
            self.conn.close_connection()
            self.close_after = True
        elif path == '/reset':
            self.conn.reset_stream(stream_id, error_code=int(query.get('code', '7')))
        else:
            self.reply(stream_id, 404, 'nothing here\n')

    def late_reply(self, stream_id):
        with self.lock:
            try:
                self.reply(stream_id, 200, 'late\n')
                self.flush()
            except (h2.exceptions.H2Error, OSError):
                pass    # the client gave up on the request, or went away


def handle(sock, peer, tls_context=None):
    try:
        if tls_context is not None:
            sock = tls_context.wrap_socket(sock, server_side=True)
            if sock.selected_alpn_protocol() != 'h2':
                log(f'{peer[0]}: the client did not ask for HTTP/2 (ALPN "h2")')
                return
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        Connection(sock, peer).run()
    except (OSError, ssl.SSLError, h2.exceptions.H2Error) as e:
        log(f'connection from {peer[0]} ended: {e!r}')
    finally:
        try:
            sock.close()
        except OSError:
            pass


def start(port, certs_dir, be_quiet=False):
    """Start both servers in background threads. Raises OSError if a port is
    taken or the certificate is missing."""
    global quiet
    quiet = be_quiet
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(os.path.join(certs_dir, 'server.pem'), os.path.join(certs_dir, 'server.key'))
    context.set_alpn_protocols(['h2'])
    srv = echo_server.tcp_listener(port)
    threading.Thread(target=echo_server.serve,
                     args=(srv, lambda s, p: handle(s, p, context)), daemon=True).start()
    srv = echo_server.tcp_listener(port + 1)
    threading.Thread(target=echo_server.serve, args=(srv, handle), daemon=True).start()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--port', type=int, default=7786)
    ap.add_argument('--certs', default=os.path.join(ROOT, 'certs'),
                    help='folder with server.pem and server.key (tools/make_certs.py)')
    ap.add_argument('--quiet', action='store_true')
    ap.add_argument('--child', action='store_true', help='end when the starting program ends')
    args = ap.parse_args()
    if args.child:
        kit_env.exit_with_parent()
    try:
        start(args.port, args.certs, args.quiet)
    except OSError as e:
        print(f'ERROR: cannot start on ports {args.port} and {args.port + 1}: {e}\n'
              '  (no certificate? start it with ./run.sh <app> h2-server, which makes one)', file=sys.stderr)
        return 1
    host = echo_server.local_ip()
    print(f'HTTP/2 test server: https://{host}:{args.port}  http://{host}:{args.port + 1}. '
          'Ctrl+C stops it.', flush=True)
    try:
        threading.Event().wait()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == '__main__':
    sys.exit(main())
