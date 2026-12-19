# Measurements

Unless a line says otherwise: ESP32 DevKit V1 (ESP32-D0WD-V3, 240 MHz, no PSRAM), ESP-IDF v6.0, the kit's default settings (debug-optimised build, default lwIP and Wi-Fi buffers), December 2026. "The computer" is a Mac on the same Wi-Fi. Wi-Fi speeds depend on the place and the access point; take them as a guide.

Figures marked **worked out** were calculated and not measured.

## Memory after Wi-Fi connects (no TLS)

| | |
|---|---|
| Free heap | 217 KB (267 KB before Wi-Fi starts, so Wi-Fi costs about 49 KB) |
| Largest free block | 110 KB |
| IRAM used | 91 of 128 KB (69%) |
| Binary | 818 KB |

## Wi-Fi connect time

| Situation | Time |
|---|---|
| From cold | 3.6 s |
| After a clean stop | 1.1 s |
| Board was reset while connected | about 11 s (the access point refuses the association for a while) |

## TCP and UDP

| | |
|---|---|
| TCP upload to the computer | 3.0 to 3.5 Mbit/s (1 MB in about 2.5 s) |
| Round trip to the computer | 11 to 14 ms |
| UDP support | 2.3 KB of flash, no IRAM, no static RAM, 276 bytes of heap for each open socket (lwIP's UDP is linked anyway, for DHCP and DNS) |
| A closed TCP connection | about 100 bytes, kept for 2 x `CONFIG_LWIP_TCP_MSL` (2 minutes by default) |

## TLS

| | |
|---|---|
| Connect and handshake with the computer (ECDHE-ECDSA P-256 in software) | 2.2 s |
| Open HTTPS client connection | 25.3 KB of heap, of which 2.2 KB is `net_http` |
| Clock from SNTP | about 4 s |
| mbedTLS libraries | about 162 KB of flash; the configuration has not been trimmed |

## HTTP and WebSocket

Throughput with 200 KB, board and computer over Wi-Fi:

| | To the board | From the board |
|---|---|---|
| HTTP | 2.3 Mbit/s | 2.7 Mbit/s |
| HTTPS | 2.35 Mbit/s | 1.5 Mbit/s |
| WebSocket binary echo | 2.4 Mbit/s | 2.4 Mbit/s |
| WebSocket binary echo over TLS | 1.9 Mbit/s | 1.9 Mbit/s |

The board as server:

| | |
|---|---|
| Two idle servers (HTTP and HTTPS) | 7.7 KB of heap |
| Each connection | a task (stack 4096 bytes plain, 6144 with TLS) and 1.4 KB, and about 28 KB more with TLS |
| Lowest free stack seen | 2136 bytes plain, 2824 bytes with TLS |
| Lowest free heap while the computer held 6 plain and then 4 TLS connections | 63 KB |

Seen in the examples: an HTTPS or `wss://` connection opens in 2.0 to 2.2 s and a `ws://` connection in 0.3 to 0.4 s; 100 KB over HTTPS arrive in 0.3 to 0.4 s; a WebSocket handler that prints leaves 1.6 KB of its 4 KB stack.

### Hand-written code against Espressif's

Flash in the integration build: `net_http` 3.7 KB, `net_ws` 2.7 KB, `net_http_server` 3.9 KB, `net_tls` 2.5 KB, together 12.9 KB. Espressif's `esp_http_client`, `esp_http_server`, `http_parser`, `esp-tls` and `tcp_transport` take 44.9 KB.

The same tests on the same network, with all three Espressif variants switched on:

| | Hand-written | Espressif |
|---|---|---|
| Integration binary | 949 KB | 1030 KB (HTTP client alone +47 KB, WebSocket client alone +29 KB) |
| HTTP, to / from the board | 2.0 / 2.7 Mbit/s | 1.8 / 1.9 Mbit/s |
| HTTPS, to / from the board | 2.1 / 1.6 Mbit/s | 0.6 / 0.5 Mbit/s |
| WebSocket 200 KB echo, each way | 2.4 to 2.7 Mbit/s | 1.3 Mbit/s |
| Two idle servers | 7.7 KB | 22.2 KB |
| Lowest free heap in the server test | 63 KB | 43 KB |

## Public web sites

`./run.sh internet`, 18 December 2026:

| | `https://google.com/` | `https://www.google.com/` |
|---|---|---|
| Status | 301 | 200 |
| Headers | 612 bytes | 1531 bytes (the client's limit is 2048) |
| Body | 220 bytes | 90 KB, in chunks |
| Connect (name lookup, TCP, TLS with an RSA chain) | 1.9 s | |
| In all | 2.4 s | 2.0 s |

The sizes for `google.com` are the ones `curl` gives on the computer.

## HTTP/2, gRPC and protobuf

### Flash (from builds)

| Part | Flash |
|---|---|
| nghttp2 | 62.7 KB: 36.1 KB of code and 26.6 KB of tables, of which 18.5 KB decode Huffman-coded headers |
| `net_http2` | 4.4 KB (4.1 KB in the example, where unused calls drop out) |
| nanopb | 8.0 KB (6.7 KB with both Kconfig switches) |
| `net_grpc` | 2.0 KB |
| ALPN in `net_tls` | 0.4 KB |

| Binary | Size |
|---|---|
| `05_tcp_echo` | 844 KB |
| `09_http2` | 978 KB |
| `10_grpc` | 988 KB |
| `11_protobuf` | 186 KB (no Wi-Fi) |
| `app_tests` | 946 KB (935 KB before; nanopb and its 4 tests are 11 KB, the ALPN hook 24 bytes) |
| `app_tests/integration` | 1047 KB (949 KB before, with 23 more tests) |

nghttp2's build settings make the integration binary 16.8 KB smaller than the kit's defaults would: 11.2 KB from `-Os` and 5.5 KB from leaving out the assertion texts. Leaving out the assertions altogether would save another 1.1 KB and was not done.

### RAM

Measured on the board on 19 December 2026, in the integration tests:

| | Heap |
|---|---|
| An open `http2_client_t` without TLS | 28.2 KB |
| The same with TLS | 49.8 KB |
| A gRPC channel over TLS, after 20 calls | 50.1 KB |

Where the memory goes. These parts are `sizeof` values from the ESP32 build and add up to 23.2 KB; the rest of the measured figure is the TCP connection and what header compression remembers:

| | |
|---|---|
| The client: 2 KB receive buffer, 512-byte send buffer, 1.4 KB for headers and trailers | 4.1 KB |
| `nghttp2_session` | 1.6 KB |
| Two header tables | 1 KB |
| nghttp2's send buffer, whose size is fixed in nghttp2 (`NGHTTP2_MAX_PAYLOADLEN`) | 16.4 KB |

Header compression remembers up to 4096 bytes of header text for received headers (about 5 KB of heap) and 512 bytes for sent ones.

### Speed

Board to a computer on the same network, over Wi-Fi, default buffers, measured on 19 December 2026:

| | Without TLS | With TLS |
|---|---|---|
| HTTP/2 download, 200 KB | 2.3 Mbit/s | 2.2 Mbit/s |
| HTTP/2 upload, 80 KB | 2.8 Mbit/s | 1.8 Mbit/s |

- Opening an HTTP/2 connection with TLS took 1.7 s, and a gRPC channel with TLS 2.0 s.
- A gRPC call on an open TLS channel took 25 ms (mean of 20).

## Video

One viewer on the same Wi-Fi, 20 s each, 18 December 2026. "Frames from the computer" means that the Wi-Fi carries the video twice, in as raw frames and out as a stream, so a camera on the board should do better.

| Frames from | Pictures a second | Stream out | Key pictures | Lowest free heap |
|---|---|---|---|---|
| the board's test pattern, 160 x 120 at 5 | 5.0 | 89 kbit/s | 2 of 100 | 158 KB |
| the computer, `testsrc`, 160 x 120 at 5 (a quarter of the macroblocks change) | 4.9 | 332 kbit/s | 2 of 98 | 155 KB |
| the computer, `testsrc2`, 160 x 120 at 5 (everything changes) | 4.0 | 970 kbit/s, with 1.2 Mbit/s of raw frames coming in | 78 of 79 | 149 KB |
| the computer, `testsrc`, 320 x 240 at 3 | 1.8 | 1.6 Mbit/s, with 2.3 Mbit/s coming in | 34 of 35 | 138 KB |

- Free heap with the pipeline set up and nobody watching: 172 KB.
- The video task (6 KB stack, core 1) left 3.6 KB unused.
- `video-check`: 94 of 94 pictures equal to the source at 160 x 120, and 38 of 39 at 320 x 240.
