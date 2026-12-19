#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""gRPC test server for the board, on Google's own gRPC library.

Usage: grpc_server.py [--port 7788] [--certs DIR] [--quiet]

  PORT    gRPC over TLS, certificate certs/server.pem
  PORT+1  gRPC without TLS

Needs the Python packages grpcio and grpcio-tools, which setup.sh installs
into .tools/kit_env: start it with  ./run.sh <app> grpc-server  (that also
makes the certificates).

Services, read from the .proto files at start:

  helloworld.Greeter    (examples/10_grpc/main/hello.proto)
    SayHello       "Hello, <name>!" and a running count

  kittest.Tester   (app_tests/integration/main/kit_test.proto)
    Echo           the request, sent back
    Fail           ends with the status code and text asked for
    Slow           answers after delay_ms
    Blob           sends size pattern bytes; reports length and sum of the bytes received
    Meta           the value of one header ("metadata") of the call
"""
import argparse
import os
import sys
import tempfile
import threading
import time
from concurrent import futures

import grpc
from grpc_tools import protoc

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import echo_server      # noqa: E402
import kit_env          # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROTOS = (os.path.join(ROOT, 'examples', '10_grpc', 'main', 'hello.proto'),
          os.path.join(ROOT, 'app_tests', 'integration', 'main', 'kit_test.proto'))

quiet = False


def log(text):
    if not quiet:
        print(text, flush=True)


def pattern(size):
    """The same bytes as live_pattern() on the board."""
    return bytes((i * 7 + (i >> 8)) & 0xFF for i in range(size))


def load_protos(out_dir):
    """Turn the .proto files into Python modules and import them.
    Returns {module name: module}, e.g. 'hello_pb2' and 'hello_pb2_grpc'."""
    args = ['protoc', f'--python_out={out_dir}', f'--grpc_python_out={out_dir}']
    args += sorted({f'-I{os.path.dirname(p)}' for p in PROTOS})
    args += [os.path.basename(p) for p in PROTOS]
    if protoc.main(args) != 0:
        raise RuntimeError('protoc failed on ' + ', '.join(PROTOS))
    sys.path.insert(0, out_dir)
    modules = {}
    for path in PROTOS:
        stem = os.path.basename(path)[:-len('.proto')]
        for name in (f'{stem}_pb2', f'{stem}_pb2_grpc'):
            modules[name] = __import__(name)
    return modules


def make_services(modules):
    hello_pb2, hello_grpc = modules['hello_pb2'], modules['hello_pb2_grpc']
    test_pb2, test_grpc = modules['kit_test_pb2'], modules['kit_test_pb2_grpc']
    codes = {code.value[0]: code for code in grpc.StatusCode}
    count_lock = threading.Lock()
    greetings = [0]

    class Greeter(hello_grpc.GreeterServicer):
        def SayHello(self, request, context):
            with count_lock:
                greetings[0] += 1
                count = greetings[0]
            log(f'SayHello({request.name!r}) from {context.peer()}')
            return hello_pb2.HelloReply(message=f'Hello, {request.name}!', count=count)

    class Tester(test_grpc.TesterServicer):
        def Echo(self, request, context):
            log(f'Echo from {context.peer()}')
            return request

        def Fail(self, request, context):
            log(f'Fail(code={request.code}) from {context.peer()}')
            context.abort(codes.get(request.code, grpc.StatusCode.UNKNOWN), request.message)

        def Slow(self, request, context):
            log(f'Slow({request.delay_ms} ms) from {context.peer()}')
            time.sleep(request.delay_ms / 1000)
            return test_pb2.Sample(text='slow reply')

        def Blob(self, request, context):
            log(f'Blob(size={request.size}, {len(request.data)} bytes) from {context.peer()}')
            return test_pb2.BlobReply(data=pattern(request.size), received=len(request.data),
                                      sum=sum(request.data))

        def Meta(self, request, context):
            metadata = dict(context.invocation_metadata())
            log(f'Meta({request.name!r}) from {context.peer()}')
            return test_pb2.MetaReply(value=metadata.get(request.name, ''))

    return ((hello_grpc.add_GreeterServicer_to_server, Greeter()),
            (test_grpc.add_TesterServicer_to_server, Tester()))


def start(port, certs_dir, be_quiet=False):
    """Start the server (it runs in its own threads) and return it. Raises
    OSError or RuntimeError if it cannot start."""
    global quiet
    quiet = be_quiet
    with open(os.path.join(certs_dir, 'server.key'), 'rb') as f:
        key = f.read()
    with open(os.path.join(certs_dir, 'server.pem'), 'rb') as f:
        cert = f.read()
    out_dir = tempfile.mkdtemp(prefix='kit_grpc_')
    server = grpc.server(futures.ThreadPoolExecutor(max_workers=8))
    for add, servicer in make_services(load_protos(out_dir)):
        add(servicer, server)
    if server.add_secure_port(f'0.0.0.0:{port}', grpc.ssl_server_credentials([(key, cert)])) == 0 or \
            server.add_insecure_port(f'0.0.0.0:{port + 1}') == 0:
        raise OSError('port in use')
    server.start()
    return server


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--port', type=int, default=7788)
    ap.add_argument('--certs', default=os.path.join(ROOT, 'certs'),
                    help='folder with server.pem and server.key (tools/make_certs.py)')
    ap.add_argument('--quiet', action='store_true')
    ap.add_argument('--child', action='store_true', help='end when the starting program ends')
    args = ap.parse_args()
    if args.child:
        kit_env.exit_with_parent()
    try:
        server = start(args.port, args.certs, args.quiet)
    except (OSError, RuntimeError) as e:
        print(f'ERROR: cannot start on ports {args.port} and {args.port + 1}: {e}\n'
              '  (no certificate? start it with ./run.sh <app> grpc-server, which makes one)', file=sys.stderr)
        return 1
    host = echo_server.local_ip()
    print(f'gRPC test server: https://{host}:{args.port} (TLS)  http://{host}:{args.port + 1} (no TLS). '
          'Ctrl+C stops it.', flush=True)
    try:
        server.wait_for_termination()
    except KeyboardInterrupt:
        server.stop(0)
    return 0


if __name__ == '__main__':
    sys.exit(main())
