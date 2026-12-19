# Testing

Tests run on the ESP32 only. There is no build of the kit for the computer. Programs on the computer, such as ffmpeg and curl, are used as the other end of a connection or to inspect what the board produced.

| Project | Command | Needs |
|---|---|---|
| `app_tests/` | `./run.sh app_tests test` | the board; Wi-Fi credentials on it for the Wi-Fi tests, which are otherwise reported as ignored |
| `app_tests/integration/` | `./run.sh integration` | the board on the same network as this computer |
| `app_tests/internet/` | `./run.sh internet` | the board on a network with internet access |
| `apps/camera_streamer/` | `./run.sh camera_streamer video-check [SECONDS]` | the app on the board, and ffmpeg on this computer |

All four exit with 0 when they pass. The test projects end with `N Tests 0 Failures ...` from Unity and then `APP_TESTS DONE: PASS`.

## Status on the board

What has run on hardware, and what has not.

| Part | Last known result on a DevKit V1 |
|---|---|
| `app_tests` without the protobuf tests | 76 tests pass (18 December 2026) |
| `app_tests`, the 4 protobuf tests (`test_nanopb.c`) | written and compile; **not run on the board yet** |
| `integration`: sockets, HTTP, WebSocket, server | 28 tests pass, and 28 checks made from the computer |
| `integration`: HTTP/2 (14 tests) | written and compile; **not run on the board yet** |
| `integration`: gRPC (9 tests) | written and compile; **not run on the board yet** |
| `internet` | 2 tests pass |
| `camera_streamer video-check` | passes |
| Examples 01 to 08 | run on the board |
| Examples `09_http2`, `10_grpc`, `11_protobuf` | compile; **not run on the board yet**. The output in their READMEs comes from a build for the computer |

**How the HTTP/2 and gRPC code was checked without a board.** `net_http2.c`, `net_grpc.c`, nghttp2, nanopb and the two live test files were built once for the computer, with stand-ins for `net_conn`, `osal` and Unity's `TEST_CASE`, TLS through OpenSSL (held to TLS 1.2 and `ECDHE-ECDSA-AES128-GCM-SHA256`), and address and undefined-behaviour checking on. That build is not in the repo.

- The 23 live tests passed against the two test servers, also with network reads cut into random small pieces, down to one byte at a time.
- The 4 protobuf tests passed. Their reference bytes come from Google's protobuf library.
- `net_http2` fetched pages from 11 public HTTP/2 servers (nghttpx, Google, Cloudflare, GitHub, Apache, Caddy, Fastly and others), with two requests on each connection and bodies of up to 1.4 MB.
- The test servers were checked with `curl --http2`, `nghttp` and a `grpcio` client.
- The `main.c` of the three examples ran with stand-ins for storage and Wi-Fi.

This does not cover `net_tls_open_alpn()` on mbedTLS, or timing and memory on the ESP32.

## Device tests: `app_tests/`

One ESP-IDF project with a file `main/test_<component>.c` for each component.

- Network code is tested against a server on the board itself, through 127.0.0.1. For HTTP, WebSocket and TLS, client and server are both on the board (`test_net_web.c`, with the handlers in `test_routes.c`).
- `CONFIG_LWIP_LOOPBACK_MAX_PBUFS=0` is set because the loopback interface otherwise drops packets once 8 are queued.
- `CONFIG_LWIP_TCP_MSL` is 1 s, so that the leak test can tell a closed connection that is still remembered from a real leak.
- Unity in ESP-IDF has no 64-bit assertions. Use the `UINT32` ones.
- Both this project and `integration/` use protobuf messages, so building them needs `third_party/nanopb` and `.tools/kit_env`, which `setup.sh` makes.

## Integration tests: `app_tests/integration/`

Put a test here only if it cannot work on loopback. `tools/integration.py` makes the certificates, starts the servers, stores the computer's address on the board as `test.host` and `test.port` through the setup prompt, and waits for the result line.

| Port | Server | Serves |
|---|---|---|
| 7777 | `tools/echo_server.py` | TCP and UDP echo |
| 7778 | | closes at once |
| 7779 | | discards and counts |
| 7780 | | nothing listens |
| 7781 | `tools/test_server.py` | HTTP and WebSocket |
| 7782 | | HTTPS and WSS |
| 7783, 7784, 7785 | | bad certificates: wrong issuer, wrong host, expired |
| 7786, 7787 | `tools/h2_server.py` (Python `h2`) | HTTP/2 over TLS with ALPN, and without TLS |
| 7788, 7789 | `tools/grpc_server.py` (Google's `grpcio`) | gRPC over TLS, and without TLS |

In the test code the ports are offsets from `test.port` (`main/live.h`). `grpc_server.py` serves `helloworld.Greeter` of the example and `kittest.Tester` of the tests, compiled from the `.proto` files when it starts.

In one test the roles are swapped: the board serves on 8080 (plain) and 8443 (TLS) and prints `SERVER TEST READY <ip> <ports>`. `integration.py` then runs `tools/board_client.py` against it and reports through `GET /done?ok=1`. On macOS the terminal program needs the Local Network permission for that; a refusal shows as `No route to host`.

## Internet tests: `app_tests/internet/`

The board fetches `https://google.com/` and `https://www.google.com/` and prints each reply's status line, headers and sizes, as `curl -s -o /dev/null -D - -w` does. The requests send `esp32` as the user agent, so that servers that are not ours do not see the project's name.

The root certificate is not built into the firmware. `app_tests/internet/root_ca.pem` (GTS Root R1, a public file) is stored on the board as `certs/root_ca.pem` before the tests run. It is not in a folder named `certs/`, because that name is git-ignored everywhere. `tools/site_root.py HOST --out FILE` makes such a file for another site: it connects with the normal certificate check and writes the root of the checked chain, taken from the computer's own trusted roots.

The test replaces the root on the board. `./run.sh integration` writes the test root back.

## Test certificates

`tools/make_certs.py` writes `certs/` in the repo root (git-ignored, ECDSA P-256):

| File | Use |
|---|---|
| `root_ca` | the root for both sides: the board trusts it as a client, the computer trusts it when the board is the server |
| `board` | the board's certificate as a server, name `esp32.test` |
| `server` | the computer's test servers |
| `wrong_host`, `expired`, `wrong_issuer` (with `other_ca`) | certificates that the board must refuse |

The root and `board` are made once and built into both test firmwares; the CMake files of the test projects run the script if they are missing. The others are made again on every integration run, because the computer's address can change. `h2-server` and `grpc-server` in `run.sh` call the script with `--if-needed`, which keeps certificates that still fit. Without it, two servers started at the same moment could end up with a certificate and a key from different runs.

Never commit `certs/`.

## Wi-Fi credentials for tests

Put them into `wifi-cred.txt` in the repo root (git-ignored):

```
WIFI SSID: <network name>
WIFI password: <password>
```

`./run.sh 04_wifi wifi-set` sends them to the board. Every app can use them afterwards.

## Video check

`./run.sh camera_streamer video-check` restarts the board, stores `video.src`, hands out frames, records the board's stream, decodes it with ffmpeg and compares every picture with the frames handed out. Nothing is compressed, so they must be equal sample for sample. It passes when at least 8 of 10 are. See [video.md](video.md).

## Known unreliable results

- The live 64 KB TCP echo test failed once in six runs: a stall of 5 s, on the first run after flashing. The cause was not found.
- Twice the computer lost a stretch of serial output during a run. A repeated run passed. See [LATER.md](../LATER.md).

## Espressif variants

`./run.sh integration espressif` runs the live tests with Espressif's implementations behind the kit's calls. They are for comparison only ([why](architecture.md#hand-written-protocols-and-espressifs)), and these failures are left as they are.

Last run on the board, 17 December 2026, with all three on: 24 of 27 board tests and 24 of 26 checks from the computer passed.

- `wss://` failed because the kit's wrapper gave the length of the certificate one too long. This is corrected in `net_ws_esp.c` and has not been run again.
- `esp_http_server` does not answer `Expect: 100-continue`. It waits for the first body byte before it calls a handler, and then sends 408.
- One connection was dropped with 6 clients at once. The suspected cause, not proven, is that the server's queued session close hits a session slot that is already in use again.
- esp-tls cannot say why it refused a certificate unless `CONFIG_MBEDTLS_SSL_KEEP_PEER_CERTIFICATE=y` is set.
- `esp_http_client_open()` in ESP-IDF v6.0 always reconnects. The wrapper therefore reuses a connection with `esp_http_client_prepare()` and `esp_http_client_request_send()`.
