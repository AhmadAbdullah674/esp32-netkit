#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""Test servers for the board to talk to, on this computer.

Usage: echo_server.py [--port 7777]

  PORT    TCP  echo: every byte received is sent back
  PORT    UDP  echo: every datagram is sent back to its sender
  PORT+1  TCP  accepts, then closes at once
  PORT+2  TCP  discard: reads until the client stops sending, then replies
               with the number of bytes received as text and closes
  PORT+3       nothing listens here (for "connection refused" tests)
"""
import argparse
import socket
import sys
import threading

quiet = False


def log(text):
    if not quiet:
        print(text, flush=True)


def local_ip():
    """This computer's address on the local network. Sends nothing."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(('192.0.2.1', 9))     # reserved test address; only selects the interface
        return s.getsockname()[0]
    except OSError:
        return '127.0.0.1'
    finally:
        s.close()


def tcp_listener(port):
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(('0.0.0.0', port))
    srv.listen(8)
    return srv


def serve(srv, handler):
    while True:
        try:
            conn, peer = srv.accept()
        except OSError:
            return
        threading.Thread(target=handler, args=(conn, peer), daemon=True).start()


def handle_echo(conn, peer):
    log(f'tcp echo: {peer[0]} connected')
    total = 0
    try:
        while True:
            data = conn.recv(65536)
            if not data:
                break
            conn.sendall(data)
            total += len(data)
    except OSError:
        pass
    finally:
        conn.close()
    log(f'tcp echo: {peer[0]} closed after {total} bytes')


def handle_close(conn, peer):
    conn.close()


def handle_discard(conn, peer):
    total = 0
    try:
        while True:
            data = conn.recv(65536)
            if not data:
                break
            total += len(data)
        conn.sendall(str(total).encode())
    except OSError:
        pass
    finally:
        conn.close()
    log(f'tcp discard: {peer[0]} sent {total} bytes')


def udp_echo(port):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(('0.0.0.0', port))
    while True:
        try:
            data, peer = sock.recvfrom(65536)
            sock.sendto(data, peer)
        except OSError:
            return


def start(port, be_quiet=False):
    """Start every server in background threads. Raises OSError if a port is taken."""
    global quiet
    quiet = be_quiet
    for offset, handler in ((0, handle_echo), (1, handle_close), (2, handle_discard)):
        srv = tcp_listener(port + offset)
        threading.Thread(target=serve, args=(srv, handler), daemon=True).start()
    threading.Thread(target=udp_echo, args=(port,), daemon=True).start()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--port', type=int, default=7777)
    args = ap.parse_args()
    try:
        start(args.port)
    except OSError as e:
        print(f'ERROR: cannot listen on port {args.port}: {e}', file=sys.stderr)
        return 1
    print(f'Echo server on {local_ip()} port {args.port} (TCP and UDP). Ctrl+C stops it.', flush=True)
    try:
        threading.Event().wait()
    except KeyboardInterrupt:
        print()
    return 0


if __name__ == '__main__':
    sys.exit(main())
