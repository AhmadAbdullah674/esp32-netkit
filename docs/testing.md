# Testing

Tests run on the ESP32 only. There is no build of the kit for the computer. Programs on the computer, such as ffmpeg and curl, are used as the other end of a connection or to inspect what the board produced.

One part has a check on the computer besides: the H.264 encoder `h264e`, whose output only a decoder can judge. `python3 tools/h264e_check.py` builds it with the computer's C compiler and decodes what it writes with ffmpeg, which must show, byte for byte, the pictures the encoder expects ([video.md](video.md#h264-with-compression)); `python3 tools/h264e_pipeline_check.py` does the same for the whole pipeline with that encoder, up to the MP4 file. Run both after a change to `components/h264e` or to the pipeline. They need no board and are no test on it: the ESP32's compiler, speed and memory are not in them.

| Project | Command | Needs |
|---|---|---|
| `app_tests/` | `./run.sh app_tests test` | the board; Wi-Fi credentials on it for the Wi-Fi tests, which are otherwise reported as ignored |
| `app_tests/integration/` | `./run.sh integration` | the board on the same network as this computer |
| the same, with the stress tests | `./run.sh integration stress` | as above |
| the build check for dynamic TLS buffers | `./run.sh integration tls-check` | no board |
| `app_tests/internet/` | `./run.sh internet` | the board on a network with internet access |
| `apps/camera_streamer/` | `./run.sh camera_streamer video-check [SECONDS]` | the app on the board, and ffmpeg on this computer |

All of them exit with 0 when they pass. The test projects end with `N Tests 0 Failures ...` from Unity and then `APP_TESTS DONE: PASS`.

## Status on the board

What has run on hardware, and what has not.

| Part | Last known result on a DevKit V1 |
|---|---|
| `app_tests` | 84 tests pass, none ignored |
| `integration` | 70 tests pass: 34 for sockets, HTTP, WebSocket and the server, 14 for HTTP/2, 9 for gRPC, 13 for WebSockets on one connection. One of them includes the checks made from the computer. The 2 stress tests are ignored here |
| `integration stress` | all 72 tests pass |
| `integration tls-check` | passes (a test of the build, without the board) |
| `internet` | 2 tests pass |
| `camera_streamer video-check` | passes: 92 of 92 pictures the same |
| Examples 01 to 13 and `camera_streamer` | built without a warning, flashed and run |

The tests named `arducam:`, `cam3a:`, `tnr:` and `h264e:` in `app_tests`, and those of the pipeline with the compressing encoder, are newer than that run and have not run on the board. Those of `h264e` compare the streams the board makes with checksums of streams that ffmpeg decoded on a computer. Those of `cam3a` and `tnr` need no camera and pass on a computer (30 December 2026: both components and their two test files built there with a stand-in for Unity's `TEST_CASE`, with address and undefined-behaviour checking on; that build is not in the repo). Six of the `arducam` tests need the camera's answers and are ignored without one; two of them are for the driver's limits for JPEG and for `arducam_capture_start()` with `arducam_capture_wait()`. What to check with a camera is listed in [video.md](video.md#noise-flicker-and-exposure-written-not-yet-run-on-a-camera).

These are the results of one run of everything on 19 December 2026, with ESP-IDF v6.0.3. The Espressif variants were not part of it; their last run is described [below](#espressif-variants).

For the second board, `BOARD=esp32s3_devkitc`, `app_tests`, `app_tests/integration`, `app_tests/internet`, `08_http_server`, `13_ws_h2` and `camera_streamer` were built on the same day, without a warning. Nothing has run on that board.

**A second check of the HTTP/2 and gRPC code.** `net_http2.c`, `net_grpc.c`, nghttp2, nanopb and the two live test files were also built once for the computer, with stand-ins for `net_conn`, `osal` and Unity's `TEST_CASE`, TLS through OpenSSL, and address and undefined-behaviour checking on. That build is not in the repo. It covered what is hard to do on a board:

- The 23 live tests passed with network reads cut into random small pieces, down to one byte at a time.
- `net_http2` fetched pages from 11 public HTTP/2 servers (nghttpx, Google, Cloudflare, GitHub, Apache, Caddy, Fastly and others), with two requests on each connection and bodies of up to 1.4 MB.
- The test servers were checked with `curl --http2`, `nghttp` and a `grpcio` client.

**The same for `net_ws_h2`,** which has several tasks on one connection: `net_ws_h2.c` and `net_ws.c` were built twice for the computer, with ThreadSanitizer and with address and undefined-behaviour checking, together with the ten live tests (without TLS) and the stress tests. No error was found, also with reads and writes cut into random pieces. The tests that need nothing special from the server also passed against nghttpx 1.47 in front of `tools/test_server.py`. That build is not in the repo either. On the board, `13_ws_h2` also ran against Hypercorn 0.18, a web server that has nothing to do with the kit, over TLS.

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
| 7786, 7787 | `tools/h2_server.py` (Python `h2`) | HTTP/2 over TLS with ALPN, and without TLS; also WebSockets over HTTP/2 |
| 7788, 7789 | `tools/grpc_server.py` (Google's `grpcio`) | gRPC over TLS, and without TLS |
| 7790 | `tools/test_server.py` | HTTPS as on 7782, but the server's bytes arrive in pieces of 1 to 7, so that the headers of TLS records are split |
| 7791 | | HTTPS as on 7782, but the server's certificate arrives in two TLS records |
| 7792 | | nothing: it breaks off each TLS handshake with the alert `no_application_protocol`, as nginx does when a client asks for HTTP/2 where there is none |
| 7793 | | HTTPS as on 7782, but a warning arrives directly before the server's certificate |
| 7794 | | HTTPS with a good certificate, but the server knows only cipher suites with CBC |
| 7795 | | HTTPS as on 7782, but one bit is wrong in the first record of data that the server sends |
| 7796 | | the same damage on a connection to 7794, so with CBC |

A run uses the ports 7777 to 7796. In the test code they are offsets from `test.port` (`main/live.h`). `grpc_server.py` serves `helloworld.Greeter` of the example and `kittest.Tester` of the tests, compiled from the `.proto` files when it starts.

`test_server.py` and `h2_server.py` share the server's side of a WebSocket, `tools/ws_session.py`, so both kinds of connection are tested with the same messages.

**Five tests for dynamic TLS buffers** (`test_net_http_live.c`) run in both builds. `./run.sh integration stress` has `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y`, and the first two expect something else there, because of what `net_tls` does with that option ([networking.md](networking.md#getting-more-memory-or-speed)):

| The server | `./run.sh integration` | `./run.sh integration stress` |
|---|---|---|
| sends its certificate in two TLS records (7791) | the request works | refused: `a TLS record does not fit its buffer (CONFIG_MBEDTLS_DYNAMIC_BUFFER)` |
| sends a warning directly before its certificate (7793) | the request works | refused with the same text |
| knows only cipher suites with CBC (7794) | the request works | the same |
| sends a reply in which one bit is wrong (7795) | the request fails with `TLS receive failed (-0x7180)`, and the next HTTPS request works | the same |
| does that with a CBC cipher suite (7796) | as above | the same |

Each of them also checks that the heap is intact and that no TLS connection is left open. The stress build has heap poisoning as well (`tools/sdkconfig.heap_check`): the heap then stops the program with `CORRUPT HEAP` if one byte is written past a block. The last two tests rely on that. After a damaged record mbedTLS sends an alert, which with the option goes into the send buffer that ESP-IDF keeps between sends. The alert has 39 bytes with GCM and 93 with CBC and SHA-384, and the buffer had 37 before the kit's patch (`tools/patches/`). That the first two do test the guard in `net_tls` was shown on the computer, with a build of the same kit code under AddressSanitizer that is not in the repo: without the kit's check of a record's size both write past the end of a heap block, and with it the connection is refused.

**Stress tests** (`test_stress_live.c`): three HTTPS and three WSS connections to the computer are open at the same time, and six tasks send and receive on them for 20 seconds. Every byte that comes back is compared, with data that differs for each connection and message, so a mix-up would be noticed. One of the HTTPS connections is closed and opened again after every 10 requests, so that TLS handshakes happen under full load. At the end all six connections must still work. The second test is the same with the three WebSockets on one connection.

`Task watchdog got triggered` with a backtrace may appear during these tests. It means that the processor was busy for 5 s without a pause. It is a report, not a crash.

They need the settings in `tools/sdkconfig.many_tls` and are ignored without them. `./run.sh integration stress` builds with these settings into `build_stress/` and runs all integration tests, so the other tests are repeated with them too. What happens with the default settings, and the figures of both, are in [measurements.md](measurements.md#many-tls-connections-at-once).

In one test the roles are swapped: the board serves on 8080 (plain) and 8443 (TLS) and prints `SERVER TEST READY <ip> <ports>`. `integration.py` then runs `tools/board_client.py` against it and reports through `GET /done?ok=1`. On macOS the terminal program needs the Local Network permission for that; a refusal shows as `No route to host`.

## The build check for dynamic TLS buffers

With `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y`, a build must stop when code other than `net_tls` opens TLS sessions ([networking.md](networking.md#the-build-check-for-dynamic-tls-buffers)). `./run.sh integration tls-check` tests that. It needs no board and flashes nothing.

The command builds a combination that must be refused: the integration tests with the settings in `tools/sdkconfig.many_tls` and with the Espressif variants, which open TLS connections through esp-tls. The build goes into `app_tests/integration/build_tls_check/`, and its output into `tls_check.log` in that folder. The test passes only if all of this is true:

- the build failed;
- it was stopped by the check, and the message names Espressif's esp-tls;
- no `.elf` or `.bin` file is left in the build folder.

It then prints `TLS CHECK TEST PASSED: the build was stopped, and no firmware is left` and exits with 0. Run it after a change to `tools/kit.cmake`, `tools/kit_tls_check.cmake`, `tools/tls_users.py` or the TLS components.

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

`./run.sh camera_streamer video-check` restarts the board, stores `video.src`, hands out frames, records the board's stream, decodes it with ffmpeg and compares every picture with the frames handed out. Which rule holds is read from the line `codec=` of the board's `/stats`. Without compression (`video.codec plain`) the pictures must be equal sample for sample, and it passes when at least 8 of 10 are. With compression (`h264`, the default since 31 December 2026) each picture is matched to the frame it is closest to, and its luma PSNR against that frame must be at least 30 dB. The second rule has only been tried on recordings made on a computer, never against a board. See [video.md](video.md).

## Known unreliable results

- The live 64 KB TCP echo test failed once in six runs: a stall of 5 s, on the first run after flashing. The cause was not found.
- The computer loses stretches of the board's serial output. In each of the seven integration runs of 19 December 2026 with ESP-IDF v6.0.3, 64 bytes of 0xFF stood in place of a line of text once or twice. That cost a line of figures each time and never a result. Earlier, a run once lost several seconds of output and timed out; a repeated run passed. See [LATER.md](../LATER.md).

## Espressif variants

`./run.sh integration espressif` runs the live tests with Espressif's implementations behind the kit's calls. They are for comparison only ([why](architecture.md#hand-written-protocols-and-espressifs)), and these failures are left as they are.

Last run on the board, 17 December 2026, with ESP-IDF v6.0 and all three on: 24 of 27 board tests and 24 of 26 checks from the computer passed. The variants have not been run with v6.0.3.

- `wss://` failed because the kit's wrapper gave the length of the certificate one too long. This is corrected in `net_ws_esp.c` and has not been run again.
- `esp_http_server` does not answer `Expect: 100-continue`. It waits for the first body byte before it calls a handler, and then sends 408.
- One connection was dropped with 6 clients at once. The suspected cause, not proven, is that the server's queued session close hits a session slot that is already in use again.
- esp-tls cannot say why it refused a certificate unless `CONFIG_MBEDTLS_SSL_KEEP_PEER_CERTIFICATE=y` is set.
- `esp_http_client_open()` in ESP-IDF v6.0 always made a new connection. The wrapper therefore reuses a connection with `esp_http_client_prepare()` and `esp_http_client_request_send()`. In v6.0.3 `esp_http_client_open()` connects only when the client is not connected. The wrapper still uses the two calls, which are the ones that `esp_http_client_open()` makes itself after connecting.
