#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""The kit's own Python environment, .tools/kit_env, and programs run in it.

ESP-IDF's Python environment cannot hold current versions of some packages
(it pins protobuf to an old one), so what the kit's protobuf and HTTP/2
tools need is installed by setup.sh in an environment of its own:

  grpcio-tools, protobuf   nanopb's generator (builds of apps with .proto
                           files) and tools/proto_decode.py
  grpcio                   tools/grpc_server.py
  h2                       tools/h2_server.py

Usage: kit_env.py        print the path of the environment's Python
                         (exit code 1 if setup.sh has not made it)

From Python: start_server() runs one of the test servers in that
environment as a child of the calling program.
"""
import os
import select
import subprocess
import sys
import threading

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PYTHON = os.path.join(ROOT, '.tools', 'kit_env', 'bin', 'python')

_children = []      # kept, so that the servers' input pipes stay open


def start_server(script, port, certs_dir, seconds=30):
    """Start tools/<script> on port and wait until it listens. The server
    ends when the calling program ends. Raises OSError if it cannot start."""
    if not os.path.exists(PYTHON):
        raise OSError('the Python environment .tools/kit_env is missing; run ./setup.sh to make it')
    child = subprocess.Popen(
        [PYTHON, os.path.join(ROOT, 'tools', script), '--port', str(port), '--certs', certs_dir,
         '--quiet', '--child'],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    _children.append(child)
    # The server prints one line when it is ready.
    ready, _, _ = select.select([child.stdout], [], [], seconds)
    if not ready or not child.stdout.readline():
        child.kill()
        raise OSError(f'tools/{script} did not start on port {port} (see its message above)')
    return child


def exit_with_parent():
    """For a server started by start_server(): end when the program that
    started it ends, however that happens. Its end closes our input."""
    def watch():
        try:
            while os.read(0, 4096):     # returns nothing once the other end is closed
                pass
        finally:
            os._exit(0)
    threading.Thread(target=watch, daemon=True).start()


if __name__ == '__main__':
    print(PYTHON)
    sys.exit(0 if os.path.exists(PYTHON) else 1)
