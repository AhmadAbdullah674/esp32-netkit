#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""Show what an encoded protobuf message contains.

Usage: proto_decode.py FILE.proto MESSAGE HEX...
       proto_decode.py FILE.proto MESSAGE @FILE     (the bytes are in FILE)

MESSAGE is the full name, package first, for example demo.Reading.
HEX is what a board printed, for example 0801120769...; spaces are allowed.

  ./run.sh 11_protobuf proto-decode main/sensor.proto demo.Reading 0801120769

Needs the Python package grpcio-tools, which setup.sh installs into
.tools/kit_env: run it through ./run.sh.
"""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main() -> int:
    if len(sys.argv) < 4 or sys.argv[1] in ('-h', '--help'):
        print(__doc__)
        return 0 if len(sys.argv) > 1 and sys.argv[1] in ('-h', '--help') else 2
    proto, message, rest = sys.argv[1], sys.argv[2], sys.argv[3:]
    if not os.path.isfile(proto):
        print(f'ERROR: no such file: {proto}', file=sys.stderr)
        return 2
    try:
        if rest[0].startswith('@'):
            with open(rest[0][1:], 'rb') as f:
                data = f.read()
        else:
            data = bytes.fromhex(''.join(rest).replace(':', ''))
    except (OSError, ValueError) as e:
        print(f'ERROR: {e}', file=sys.stderr)
        return 2
    try:
        import grpc_tools   # noqa: F401
    except ImportError:
        print('ERROR: the Python package grpcio-tools is missing. Run ./setup.sh, and start this '
              'through ./run.sh <app> proto-decode.', file=sys.stderr)
        return 2
    # protoc reads the bytes from its input and prints the fields as text.
    # The second folder is for files that import nanopb.proto.
    folder = os.path.dirname(os.path.abspath(proto))
    result = subprocess.run(
        [sys.executable, '-m', 'grpc_tools.protoc', f'--decode={message}', f'-I{folder}',
         '-I' + os.path.join(ROOT, 'third_party', 'nanopb', 'generator', 'proto'), os.path.basename(proto)],
        input=data, stdout=subprocess.PIPE)
    if result.returncode != 0:
        return result.returncode    # protoc has said why
    text = result.stdout.decode(errors='replace')
    print(f'{message}, {len(data)} bytes:')
    print(text if text.strip() else '(every field has its default value)\n', end='')
    return 0


if __name__ == '__main__':
    sys.exit(main())
