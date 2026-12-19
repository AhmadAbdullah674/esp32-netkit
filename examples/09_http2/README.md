# 09_http2

HTTP/2 requests from the board, over TLS, with the `net_http2` component (built on the nghttp2 library). The calls look like those of `net_http` for HTTP/1.1: one call for a GET or a POST, or a client object for many requests on one connection.

For a board, HTTP/2 does little that HTTP/1.1 does not, and it costs about 63 KB more flash and about 21 KB more RAM per open connection (see Cost below). Use it when the server asks for it: gRPC does (`10_grpc`), and so do some cloud interfaces.

Needs Wi-Fi credentials on the board (see `04_wifi`). The board and the computer must be on the same network, and the board needs the internet once at start, for the time: TLS checks the dates of certificates.

## Run

```bash
./run.sh 09_http2 flash
./run.sh 09_http2 set-host      # stores this computer's address on the board (setting echo.host)
./run.sh 09_http2 h2-server     # terminal 1: the test server, port 7786 (TLS) and 7787 (no TLS); leave it running
./run.sh 09_http2 monitor       # terminal 2: the board's output
```

The first time, macOS may ask whether Python may accept incoming connections: allow it.

`h2-server` needs the Python environment `.tools/kit_env`, which `./setup.sh` makes. It also makes the server's certificate (in `certs/`, for this computer's address). That certificate is signed by the kit's test root, `certs/root_ca.pem`, which the build puts into the example; the example hands it to `net_tls` as the root to trust.

## Expected output

```
GET https://192.168.x.x:7786/hello: status 200, 34 bytes: hello from the HTTP/2 test server
HTTP/2 connection open
POST /echo #1: status 200, application/json, body {"seq": 1}, 24 ms
GET /trailers: status 200, 30 bytes, trailer x-length: 30
POST /echo #2: status 200, application/json, body {"seq": 2}, 22 ms
GET /trailers: status 200, 30 bytes, trailer x-length: 30
```

Every tenth round is followed by a heap and stack report. Stop the server with Ctrl+C and the board reports it. Start the server again and the next round connects by itself, which takes about 2 s because of the TLS handshake:

```
Failed: connection refused. Is the server running? Trying again in 5 s
Failed: connection refused. Is the server running? Trying again in 5 s
POST /echo #7: status 200, application/json, body {"seq": 7}, 2311 ms
GET /trailers: status 200, 30 bytes, trailer x-length: 30
```

## What is different from HTTP/1.1

- **`https://` means TLS plus an agreement.** During the TLS handshake the client asks for HTTP/2 by name ("h2") and the server must say yes. A server that only speaks HTTP/1.1 is refused: `the server does not speak HTTP/2 on this port`.
- **`http://` means HTTP/2 from the first byte**, without TLS. Only servers set up for that understand it (this test server on port 7787, gRPC servers inside a private network). Web servers answer `http://` with HTTP/1.1.
- **Headers are compressed**, and each side remembers the headers it has seen, so a repeated request takes a few bytes.
- **Trailers**: headers that come after the body (`http2_client_trailer()`). gRPC reports the result of a call this way.
- **One connection for everything.** HTTP/2 can carry many requests at the same time on one connection; this client runs one at a time, which is what keeps it small.

The request and reply structures are those of `net_http.h`, so code moves between the two by changing `http_` to `http2_`. Differences are listed at the top of `components/net_http2/include/net_http2.h`.

## Cost

Measured in this example's build (ESP-IDF v6.0.3, the kit's default settings, 19 December 2026):

| | Flash |
|---|---|
| nghttp2 (HTTP/2 itself) | 62.7 KB |
| `net_http2` (the calls above) | 4.1 KB |
| whole example | 974 KB |

For comparison, the HTTP/1.1 client `net_http` is 3.7 KB.

RAM, per open connection, measured on the board in the integration tests: 27 to 28 KB of heap without TLS and 48 to 51 KB with it. 16 KB of that is a send buffer inside nghttp2 whose size is fixed. An HTTP/1.1 client (`net_http`) over TLS takes 25 KB.

## Things to try

- Ask the server from the computer, to compare: `curl --http2 --cacert certs/root_ca.pem https://<address>:7786/hello`
- Without TLS: change `https` to `http` in `main.c` and store the other port, `./run.sh 09_http2 set h2.port 7787`.
- Other addresses of the test server: `/big?size=100000` (read it in pieces with `http2_client_read()`), `/headers`, `/status?code=404`, `/slow?ms=3000`. The list is at the top of `tools/h2_server.py`.
- A server on the internet: build the root certificate that server's certificate comes from into the app in place of `certs/root_ca.pem` (the `EMBED_TXTFILES` line in `main/CMakeLists.txt`), and use its address in `main.c`.
