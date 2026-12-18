# 10_grpc

The board calls a gRPC service on your computer: it sends a `HelloRequest` with a name and gets a `HelloReply` with a greeting, every 5 seconds, over TLS. The `net_grpc` component does the call; the messages are protobuf, turned into C structures by nanopb.

gRPC here means the plain kind of call, one request message and one reply message ("unary"). Streaming calls are not built in.

Needs Wi-Fi credentials on the board (see `04_wifi`). The board and the computer must be on the same network, and the board needs the internet once at start, for the time: TLS checks the dates of certificates. For protobuf by itself, without a network, see `11_protobuf` first.

## The files that matter

`main/hello.proto` describes the service and its messages:

```proto
package helloworld;

service Greeter {
  rpc SayHello (HelloRequest) returns (HelloReply);
}

message HelloRequest { string name = 1; }
message HelloReply   { string message = 1; uint32 count = 2; }
```

`main/hello.options` gives each text field a largest size, so it becomes a `char` array in the C structure.

`main/CMakeLists.txt` names the `.proto` file, and the build turns it into `hello.pb.h` and `hello.pb.c`:

```cmake
idf_component_register(SRCS "main.c" PRIV_REQUIRES ... net_grpc nanopb ...)
kit_proto("hello.proto")
```

The call in `main.c`. The method name is `/package.Service/Method`, taken from the `.proto` file:

```c
helloworld_HelloRequest request = helloworld_HelloRequest_init_zero;
helloworld_HelloReply reply;
grpc_status_t status;
snprintf(request.name, sizeof(request.name), "esp32 #%u", (unsigned)seq);

if (grpc_call(ch, "/helloworld.Greeter/SayHello",
              helloworld_HelloRequest_fields, &request,
              helloworld_HelloReply_fields, &reply, &status)) {
    printf("%s\n", reply.message);
} else {
    printf("failed: %s: %s\n", grpc_status_name(status.code), status.message);
}
```

## Run

```bash
./run.sh 10_grpc flash
./run.sh 10_grpc set-host       # stores this computer's address on the board (setting echo.host)
./run.sh 10_grpc grpc-server    # terminal 1: the test server, port 7788 (TLS) and 7789 (no TLS); leave it running
./run.sh 10_grpc monitor        # terminal 2: the board's output
```

The first time, macOS may ask whether Python may accept incoming connections: allow it.

`grpc-server` runs `tools/grpc_server.py`, which is built on Google's gRPC library for Python and reads the same `hello.proto`. It needs the Python environment `.tools/kit_env`, which `./setup.sh` makes. It also makes the server's certificate (in `certs/`), signed by the kit's test root, which the build puts into the example.

## Expected output

Not yet run on a board. These lines come from the same `main.c` built for the computer and run against the same server; only the address is changed to what a board would show. On the board the times will be longer (the TLS handshake at the start alone takes about 2 s there), and every tenth call is followed by a heap and stack report.

```
gRPC channel to https://192.168.x.x:7788 open
SayHello("esp32 #1"): "Hello, esp32 #1!", greeting number 1, 11 ms
SayHello("esp32 #2"): "Hello, esp32 #2!", greeting number 2, 5 ms
SayHello("esp32 #3"): "Hello, esp32 #3!", greeting number 3, 5 ms
```

Stop the server with Ctrl+C and the calls fail with a gRPC status; start it again and the next call connects by itself (the server counts from 1 again):

```
SayHello failed: UNAVAILABLE: connection refused
SayHello failed: UNAVAILABLE: connection refused
SayHello("esp32 #5"): "Hello, esp32 #5!", greeting number 1, 16 ms
```

## When a call fails

`grpc_call()` returns false and fills in `status`: a code and a text. The code is the server's (`NOT_FOUND`, `PERMISSION_DENIED`, ...) when the server answered, or one of these from the client itself:

| Code | Meaning here |
|---|---|
| `UNAVAILABLE` | no connection, or it broke during the call |
| `DEADLINE_EXCEEDED` | no reply within the channel's timeout (the second argument of `grpc_open()`) |
| `INTERNAL` | the reply could not be used, for example a text longer than its field in `hello.options` |
| `UNIMPLEMENTED`, `UNKNOWN` | the other side is not a gRPC server, or does not have this method |

A failed call does not end the channel: the next call uses it again, and reconnects if needed.

## Your own service

1. Put the `.proto` file of the service in `main/`, with an `.options` file that gives every `string`, `bytes` and `repeated` field a size.
2. Name it in `main/CMakeLists.txt`: `kit_proto("<name>.proto")`.
3. Call `grpc_call()` with `"/<package>.<Service>/<Method>"` and the two message structures.

Headers such as an access token go with every call after `grpc_set_metadata()`.

Because the service here is the "Greeter" of the gRPC quick-start guides, the hello-world server of any gRPC language answers this example too. Those listen without TLS, usually on port 50051: change `https` to `http` in `main.c` and store the port with `./run.sh 10_grpc set grpc.port 50051`.

## Cost

Measured in this example's build (ESP-IDF v6.0, the kit's default settings):

| | Flash |
|---|---|
| nghttp2 (HTTP/2) | 62.7 KB |
| `net_http2` | 3.1 KB |
| nanopb (protobuf) | 8.0 KB |
| `net_grpc` | 1.9 KB |
| whole example | 988 KB |

RAM: what an HTTP/2 connection takes (about 23 KB of heap, plus about 23 KB for TLS; see `09_http2`), and during a call one block the size of the encoded request. The reply is decoded as it arrives, without a copy of the whole message. Not measured on a board yet.

## Things to try

- In `main/hello.options`, change the size of `HelloReply.message` from 64 to 8 and build again: the greeting no longer fits its field, and the call fails with `INTERNAL: the reply message could not be decoded (string overflow)`.
- Call a method that does not exist, `"/helloworld.Greeter/Nope"`: status `UNIMPLEMENTED`.
- Without TLS: change `https` to `http` in `main.c` and store the other port, `./run.sh 10_grpc set grpc.port 7789`.
