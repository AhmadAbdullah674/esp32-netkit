# Measurements

Unless a line says otherwise: ESP32 DevKit V1 (ESP32-D0WD-V3 running at 160 MHz, which is ESP-IDF's default, no PSRAM), ESP-IDF v6.0.3, the kit's default settings (debug-optimised build, default lwIP and Wi-Fi buffers), 19 December 2026. "The computer" is a Mac on the same Wi-Fi. Wi-Fi speeds depend on the place and the access point; take them as a guide.

Figures marked **worked out** were calculated and not measured.

A range from the integration tests covers the 5 runs of `./run.sh integration` on that day, or the 2 runs of `./run.sh integration stress` where dynamic TLS buffers are named. Speeds differed a lot between these runs, so the tables give the range and the middle run. Sizes of binaries are from the builds of that day, and sizes of single components are read from the map files of those builds. For binaries 1 KB is 1024 bytes, as in the line `binary size` of a build; for single components and for the heap it is 1000 bytes.

Figures marked **(v6.0)** were measured earlier in December 2026 with ESP-IDF v6.0 and have not been measured again with v6.0.3. They are: the Wi-Fi connect time after a reset, the round trip, the flash cost of UDP and of ALPN, the closed TCP connection, TLS at 240 MHz, what a connection to the board's server costs, the comparison with Espressif's code, nanopb with both switches, the effect of nghttp2's build settings, the `sizeof` values for HTTP/2, the stress test with default settings and with smaller network buffers, and the video figures except the last `video-check`.

## Memory after Wi-Fi connects (no TLS)

| | |
|---|---|
| Free heap | 217 KB (266 KB before Wi-Fi starts, so Wi-Fi costs about 49 KB) |
| Largest free block | 110 KB |
| IRAM used | 91 of 128 KB (70%) |
| Binary (`04_wifi`) | 819 KB |

## Wi-Fi connect time

| Situation | Time |
|---|---|
| From cold | 3.1 to 3.2 s (3 starts) |
| After a clean stop | 1.2 s |
| Board was reset while connected | about 11 s (the access point refuses the association for a while) **(v6.0)** |

## TCP and UDP

| | |
|---|---|
| TCP upload to the computer | 1.8 to 3.4 Mbit/s (1 MB in 2.4 to 4.6 s; 6 runs of both builds, the middle ones 2.8 and 3.1 Mbit/s) |
| Round trip to the computer | 11 to 14 ms **(v6.0)** |
| UDP support | 2.3 KB of flash, no IRAM, no static RAM **(v6.0)**; 260 bytes of heap for each open socket (lwIP's UDP is linked anyway, for DHCP and DNS) |
| A closed TCP connection | about 100 bytes, kept for 2 x `CONFIG_LWIP_TCP_MSL` (2 minutes by default) **(v6.0)** |

## TLS

| | |
|---|---|
| Connect and handshake with the computer (ECDHE-ECDSA P-256 in software) | 1.4 to 1.7 s |
| Open HTTPS client connection | 25.2 to 25.3 KB of heap in four runs and 23.8 KB in one; 2.2 KB of it is `net_http` |
| Connect and handshake at 240 MHz (`CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_240=y`) | 1.2 to 1.5 s, when the default speed gave 1.7 to 2.2 s **(v6.0)** |
| Clock from SNTP | 1.4 to 4.2 s |
| mbedTLS libraries | about 154 KB of flash (`libtfpsacrypto`, `libmbedtls` and `libmbedx509` in the integration build); the configuration has not been trimmed |

## HTTP and WebSocket

Throughput with 200 KB, board and computer over Wi-Fi:

| | To the board | From the board |
|---|---|---|
| HTTP | 0.5 to 3.0 Mbit/s (middle run 1.8) | 2.4 to 2.9 Mbit/s (2.8) |
| HTTPS | 0.9 to 2.6 Mbit/s (2.2) | 0.5 to 1.6 Mbit/s (1.5) |
| WebSocket binary echo | 1.0 to 3.1 Mbit/s (2.8) | the same: the time is taken for both ways together |
| WebSocket binary echo over TLS | 1.6 to 2.1 Mbit/s (2.0) | the same |

The board as server:

| | |
|---|---|
| Two idle servers (HTTP and HTTPS) | 7.3 KB of heap |
| Each connection | a task (stack 4096 bytes plain, 6144 with TLS) and 1.4 KB, and about 28 KB more with TLS **(v6.0)** |
| Lowest free stack seen | 1940 bytes plain, 2800 bytes with TLS |
| Lowest free heap while the computer held 6 plain and then 4 TLS connections | 60 to 61 KB |

Seen in the examples: `06_https_get` opened an HTTPS connection in 1.6 s and `07_websocket` a `wss://` connection in 2.2 s; 100 KB over HTTPS arrived in 0.3 to 0.6 s. A `ws://` connection opens in 0.3 to 0.4 s, and a WebSocket handler that prints leaves 1.6 KB of its 4 KB stack **(v6.0)**.

### Hand-written code against Espressif's

Everything in this section is **(v6.0)**, from 17 December 2026. The Espressif variants were not built for measuring or run again with v6.0.3.

Flash in the integration build: `net_http` 3.7 KB, `net_ws` 2.7 KB, `net_http_server` 3.9 KB, `net_tls` 2.5 KB, together 12.9 KB. Espressif's `esp_http_client`, `esp_http_server`, `http_parser`, `esp-tls` and `tcp_transport` take 44.9 KB.

For the kit's four components alone, the integration build of 19 December with v6.0.3 gives 14.2 KB of flash: `net_http` 3.8 KB, `net_ws` 3.1 KB, `net_http_server` 4.0 KB, `net_tls` 3.4 KB. The comparison was not repeated, so do not set this figure against the 44.9 KB.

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

`./run.sh internet`, 19 December 2026, one run:

| | `https://google.com/` | `https://www.google.com/` |
|---|---|---|
| Status | 301 | 200 |
| Headers | 612 bytes | 1531 bytes (the client's limit is 2048) |
| Body | 220 bytes | 90 KB, in chunks |
| Connect (name lookup, TCP, TLS with an RSA chain) | 1.7 s | 1.1 s |
| In all | 1.9 s | 1.7 s |

The sizes for `google.com` are the ones `curl` gives on the computer.

## HTTP/2, gRPC and protobuf

### Flash (from builds)

| Part | Flash |
|---|---|
| nghttp2 | 62.7 KB in the examples: 36.1 KB of code and 26.6 KB of tables, of which 18.5 KB decode Huffman-coded headers. 63.9 KB in the integration build, which uses more of it |
| `net_http2` | 4.4 KB (4.1 KB in the example, where unused calls drop out) |
| nanopb | 8.0 KB (6.7 KB with both Kconfig switches **(v6.0)**) |
| `net_grpc` | 2.0 KB (1.9 KB in the example) |
| `net_ws_h2` | 4.9 KB |
| ALPN in `net_tls` | 0.4 KB **(v6.0)** |

| Binary | Size |
|---|---|
| `01_hello` | 123 KB (no Wi-Fi) |
| `04_wifi` | 819 KB |
| `05_tcp_echo` | 842 KB |
| `06_https_get` | 911 KB |
| `07_websocket` | 906 KB |
| `08_http_server` | 901 KB |
| `09_http2` | 974 KB |
| `10_grpc` | 983 KB |
| `11_protobuf` | 186 KB (no Wi-Fi) |
| `12_cpp` | 919 KB |
| `13_ws_h2` | 981 KB |
| `camera_streamer` | 1001 KB (31 December 2026, with the encoder `h264e` in the pipeline, built for speed: 18 KB more than the build before it); 982 KB (30 December 2026, with the white balance by the board, the noise filter and the exposure of whole flickers); 970 KB with the camera (29 December 2026); 924 KB before |
| `app_tests` | 965 KB (84 tests) |
| `app_tests/integration` | 1079 KB (72 tests); 1086 KB with the settings of `./run.sh integration stress` |
| `app_tests/internet` | 914 KB |

For the second board, `BOARD=esp32s3_devkitc`, the same builds are 12 to 14 KB larger: `app_tests` 978 KB, `app_tests/integration` 1091 KB, `app_tests/internet` 927 KB, `08_http_server` 914 KB, `13_ws_h2` 994 KB, `camera_streamer` 937 KB.

**(v6.0)**, 18 December 2026: nanopb and its 4 tests made `app_tests` 11 KB larger, and the ALPN hook 24 bytes. nghttp2's build settings make the integration binary 16.8 KB smaller than the kit's defaults would: 11.2 KB from `-Os` and 5.5 KB from leaving out the assertion texts. Leaving out the assertions altogether would save another 1.1 KB and was not done.

### RAM

Measured on the board on 19 December 2026, in the integration tests:

| | Heap |
|---|---|
| An open `http2_client_t` without TLS | 26.6 to 28.2 KB (4 runs) |
| The same with TLS | 47.8 to 51.1 KB (4 runs) |
| A gRPC channel over TLS, after 20 calls | 49.8 to 51.1 KB |

Where the memory goes. These parts are `sizeof` values from the ESP32 build **(v6.0)** and add up to 23.2 KB; the rest of the measured figure is the TCP connection and what header compression remembers:

| | |
|---|---|
| The client: 2 KB receive buffer, 512-byte send buffer, 1.4 KB for headers and trailers | 4.1 KB |
| `nghttp2_session` | 1.6 KB |
| Two header tables | 1 KB |
| nghttp2's send buffer, whose size is fixed in nghttp2 (`NGHTTP2_MAX_PAYLOADLEN`) | 16.4 KB |

Header compression remembers up to 4096 bytes of header text for received headers (about 5 KB of heap) and 512 bytes for sent ones.

### Speed

Board to a computer on the same network, over Wi-Fi, default buffers, 5 runs:

| | Without TLS | With TLS |
|---|---|---|
| HTTP/2 download, 200 KB | 2.0 to 2.9 Mbit/s (middle run 2.3) | 1.7 to 2.5 Mbit/s (2.1) |
| HTTP/2 upload, 80 KB | 3.1 to 3.6 Mbit/s (3.3) | 0.9 to 2.5 Mbit/s (2.3) |

- Opening an HTTP/2 connection with TLS took 1.5 to 1.8 s (4 runs), and a gRPC channel with TLS 1.4 to 2.0 s.
- A gRPC call on an open TLS channel took 20 to 23 ms (the mean of 20 calls in each run).

## Many TLS connections at once

The stress test (`app_tests/integration/main/test_stress_live.c`): three HTTPS and three WSS connections to the computer, six tasks that send and receive for 20 seconds, messages of 1 to 10,000 bytes, every byte compared. One HTTPS connection is closed and opened again after every 10 requests. All on 19 December 2026:

- The column for dynamic TLS buffers is from the 2 runs of `./run.sh integration stress` with ESP-IDF v6.0.3 and the lock that `net_ws_h2` has now ([websocket-sharing.md](websocket-sharing.md#what-keeps-the-websockets-apart)).
- The columns for the default settings and for smaller network buffers are **(v6.0)**, three rounds each, and for the WebSockets on one connection with the earlier lock of `net_ws_h2`. They were not run again.

| Six separate connections | Default settings (v6.0) | Smaller network buffers (v6.0) | Dynamic TLS buffers |
|---|---|---|---|
| Rounds passed | 2 of 3 | 3 of 3 | 2 of 2 |
| Free heap when all six are open | 47 to 49 KB | 54 to 56 KB | 177 KB |
| Lowest free heap | 16 bytes | 672 bytes | 52 and 70 KB |
| Traffic of all six, each way | 181 to 388 kbit/s | 852 to 881 kbit/s | 874 and 905 kbit/s |
| Slowest single exchange | 11.7 s | 0.8 s | 0.8 s |
| Failed attempts to open the connection again | 48 | 2 | 0 |

| Three HTTPS connections, three WebSockets on one connection | Default settings (v6.0, earlier lock) | Smaller network buffers (v6.0, earlier lock) | Dynamic TLS buffers |
|---|---|---|---|
| Rounds passed | 2 of 3 | 3 of 3 | 2 of 2 |
| Free heap when all are open | 51 to 52 KB | 57 to 59 KB | 137 KB |
| Lowest free heap | not known | 1.4 KB (one round) | 42 and 50 KB |
| Traffic of all, each way | 587 to 645 kbit/s | 605 to 646 kbit/s | 595 and 606 kbit/s |
| Slowest single exchange | 2.0 s | 1.3 s | 1.5 s |

With dynamic TLS buffers, ESP-IDF v6.0 and the earlier lock, four rounds had given 138 to 141 KB of free heap with the shared connection open, a lowest free heap of 24 KB, 554 to 667 kbit/s and a slowest exchange of 2.3 s. What each WebSocket carried is in [websocket-sharing.md](websocket-sharing.md#what-it-costs).

"Not known": the board records only the lowest value since it started, and the test with six connections, which runs first, had already been lower.

- **Default settings (v6.0):** the buffers of six TLS connections hold about 150 KB all the time. The Wi-Fi and TCP buffers then take all that is left, and connections stall, probably because packets are dropped for want of memory and have to be sent again. One round failed because an exchange timed out after 15 s, one because there was no memory to encrypt a message. No byte was wrong and nothing crashed. An earlier version of the test, which did not try again when a connection could not be opened for want of memory, failed both tests with these settings.
- **Smaller network buffers (v6.0):** `CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM=6`, `CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM=12`, `CONFIG_ESP_WIFI_DYNAMIC_TX_BUFFER_NUM=12`, `CONFIG_LWIP_TCP_SND_BUF_DEFAULT=2880`, `CONFIG_LWIP_TCP_WND_DEFAULT=2880`. This cures the stalls but leaves no reserve. The speed of a single connection with these settings was not measured.
- **Dynamic TLS buffers:** `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y` alone, the line in `tools/sdkconfig.many_tls`. The lowest free heap differs from run to run (42 to 70 KB in these two runs, 24 to 69 KB in the four rounds with v6.0), because it depends on how many records arrive at the same moment. An open HTTPS connection took 3.3 KB of heap in place of 25.2 KB, an open WSS connection 2.6 KB in place of 24.6 KB.
- Opening a connection again took up to 5.0 s while the others were busy, against 1.4 to 1.9 s on an idle board: the handshake is computed on the same processor. With v6.0 it was up to 5.7 s, and 9.2 s with the default settings.
- With enough memory the processor is the limit. In these runs, the two with v6.0.3 among them, both cores were at times busy for more than 5 s without a pause, and then ESP-IDF's task watchdog prints `Task watchdog got triggered` and a backtrace. That is a report, not a crash, and the program goes on. An app with such a load can raise `CONFIG_ESP_TASK_WDT_TIMEOUT_S`.
- A task that only sends and receives over TLS used up to 2.3 KB of its stack (2.7 KB with v6.0), the one that also does handshakes 4.0 KB (3.9 KB with v6.0).

## Several WebSockets on one connection

Heap, time, speed and flash of `net_ws_h2`, next to a connection for each WebSocket: [websocket-sharing.md](websocket-sharing.md#what-it-costs).

## Video

One viewer on the same Wi-Fi, 20 s each, 18 December 2026. Everything in this section is **(v6.0)**, except the last line. "Frames from the computer" means that the Wi-Fi carries the video twice, in as raw frames and out as a stream, so a camera on the board should do better.

| Frames from | Pictures a second | Stream out | Key pictures | Lowest free heap |
|---|---|---|---|---|
| the board's test pattern, 160 x 120 at 5 | 5.0 | 89 kbit/s | 2 of 100 | 158 KB |
| the computer, `testsrc`, 160 x 120 at 5 (a quarter of the macroblocks change) | 4.9 | 332 kbit/s | 2 of 98 | 155 KB |
| the computer, `testsrc2`, 160 x 120 at 5 (everything changes) | 4.0 | 970 kbit/s, with 1.2 Mbit/s of raw frames coming in | 78 of 79 | 149 KB |
| the computer, `testsrc`, 320 x 240 at 3 | 1.8 | 1.6 Mbit/s, with 2.3 Mbit/s coming in | 34 of 35 | 138 KB |

- Free heap with the pipeline set up and nobody watching: 172 KB.
- The video task (6 KB stack, core 1) left 3.6 KB unused.
- `video-check`: 94 of 94 pictures equal to the source at 160 x 120, and 38 of 39 at 320 x 240.
- `video-check` with v6.0.3, 19 December 2026, `testsrc` at 160 x 120: 92 pictures in 20 s (4.6 a second), 307 kbit/s, 2 key pictures, and all 92 equal to the source.

With the Arducam Mini 2MP Plus, v6.0.3, 29 December 2026: one viewer on the same Wi-Fi, 15 s each, SPI at 8 MHz, the camera pointed at a ceiling with a lamp.

| Mode | Pictures a second | Stream out | Key pictures | Lowest free heap |
|---|---|---|---|---|
| `camera-mjpeg`, 640 x 480, at most 10 a second, `cam.slow` 1 (the default until 30 December 2026; it is 2 now) | 9.3 | 788 kbit/s, 10.5 KB a picture | (every JPEG is whole) | 178 KB |
| `camera-mjpeg`, 800 x 600, at most 30 a second, `cam.slow` 2, one picture ahead (`cam.ahead` 1; on 2026-12-30, 6 s each, pictures of 22 to 28 KB) | 7.1 to 7.4 | 1.25 to 1.62 Mbit/s | (every JPEG is whole) | 127 to 132 KB |
| the same with `cam.ahead` 0 | 4.7 to 4.8 | 1.04 to 1.06 Mbit/s | (every JPEG is whole) | (not read apart) |
| the same with `cam.ahead` 1 and `cam.slow` 1 | 8.5 (one run) | 1.71 Mbit/s | (every JPEG is whole) | 127 KB |
| `camera`, 160 x 120 at 5, through the pipeline | 4.4 | 1.07 Mbit/s | 66 of 67 | 150 KB |
| `camera-raw`, 160 x 120, at most 5 a second | 3.9 to 4.1 (three recordings; a fourth, the first after start-up, gave 1.3) | 1.2 to 1.3 Mbit/s | (every picture is whole) | 174 KB |

- One JPEG of 640 x 480 by `/snapshot.jpg`: 10.4 to 10.5 KB, 0.18 to 0.33 s from request to last byte.
- The video task left 3.7 KB of its 6 KB stack unused with the camera.
- Nearly every picture through the pipeline was a key picture, with `video.threshold` 3 and a scene that stood still. The cause has not been looked into.
- One uncompressed picture of 160 x 120 by `/frame.yuv`: 38400 bytes, 0.40 to 0.70 s. With `video.fps` 10 the raw stream gave 4.8 pictures a second.
- The three rows above were measured before the sensor's clock for uncompressed pictures was changed (next table), and not again since.

Wrong bytes in uncompressed pictures, by the sensor's clocks. Counted on six pictures of the sensor's colour bars at each setting, without Wi-Fi, 29 December 2026: single bytes far from both neighbours of their kind. About 20 to 90 of them at 160 x 120 are the scene showing through the bars, not errors; "top bit" counts only bytes whose top bit is the wrong one.

| Size | Sensor's clock, pixel divider | Pictures a second | Wrong top bits in six pictures |
|---|---|---|---|
| 160 x 120 | full, automatic (as first written) | 62 to 63 | 716 to 1060 |
| 160 x 120 | full, 8 (the driver now) | 63 | 0 |
| 320 x 240 | full, automatic | 62 to 63 | 18600 to 22900 |
| 320 x 240 | half, 4 (the driver now) | 31 | 0 |
| 640 x 480 | full, automatic | 31 | 144000 to 148100 |
| 640 x 480 | a quarter, 2 (the driver now) | 8 | 0 |
| 800 x 600 | full, automatic | 31 | 251100 to 252200 |
| 800 x 600 | every other value tried | no picture | |

The driver's own set-up, checked the same way afterwards: 0 wrong top bits at 160 x 120, 240 x 180, 320 x 240, 480 x 360 and 640 x 480. One stored 160 x 120 picture read at 8, 8, 4 and 1 MHz: 0 of 38400 bytes differed.

Tinted rows by the sensor's limits (`arducam_set_tune()`). 160 x 120 YUYV of a still scene in room light, Wi-Fi off, 12 pictures for each row of the table, one run. A row counts as tinted when its mean U is 3 or more away from the median of the same row over the 12 pictures, after the picture's own median shift is taken off. The exposure was 335 lines, the longest, in every row.

| `slow` | `gain_max` | Gain the sensor used | Mean Y | Tinted rows a picture | Sensor's pictures a second | Capture, median |
|---|---|---|---|---|---|---|
| 1 | 8 | 5.8 | 130 | 12.8 | 62 | 30 ms |
| 1 | 4 | 3.9 | 105 | 10.6 | 63 | 29 ms |
| 1 | 2 | 1.9 | 67 | 8.8 | 62 | 30 ms |
| 2 | 8 | 2.8 | 130 | 0.8 | 31 | 40 ms |
| 2 | 4 | 2.6 to 2.9 | 129 | 1.2 | 32 | 40 ms |
| 4 | 8 | 1.3 | 128 | 0.1 | 16 | 105 ms |
| 4 | 2 | 1.3 | 128 | 0.2 | 16 | 105 ms |

At 320 x 240 (6 pictures each): 3.8 tinted rows a picture at `slow` 1 (31 a second, gain 2.8), 0.0 at `slow` 2 (15 a second, gain 1.3). Colour bars at 160 x 120 with `slow` 2 and 4 and at 320 x 240 with `slow` 2: no wrong top bit in 6 pictures each. Brightness: mean Y 85, 129 and 154 at `ae_level` -2, 0 and 2 (2 pictures each). White balance at `slow` 2, mean U and V: automatic 125 and 125; sunny 114 and 163; office 135 and 152; home 151 and 137 (2 pictures each, one lamp). JPEG 640 x 480: 31, 15 and 8 pictures a second at `slow` 1, 2 and 4, of 16.5 to 19 KB; at 8 a second the sensor's brightness reading was 29, against about 60 in the other runs, 3 s after the set-up, so the exposure had probably not settled; how long it needs was not measured. `camera_streamer` grew by 1280 bytes with these calls and its settings.

**Not from the board:** the encoder `h264e` on a computer, 31 December 2026 (`tools/h264e_check.py`, and for the sizes `tools/h264e_check.c` run by hand). Sizes in bytes for 20 pictures of 160 x 120, a key picture first, the last picture kept; dB is the luma PSNR against the source.

| Pictures | `qp` 20 | `qp` 26 | `qp` 32 | Key picture at `qp` 26 |
|---|---|---|---|---|
| ffmpeg `testsrc2` (everything changes) | 61.8 KB, 48.3 dB | 43.5 KB, 42.6 dB | 30.2 KB, 36.9 dB | 3.0 KB |
| ffmpeg `mandelbrot` (a zoom) | 43.0 KB, 43.7 dB | 27.0 KB, 38.8 dB | 15.4 KB, 33.9 dB | 3.3 KB |
| eight different camera pictures, each a new scene (8 pictures, not 20) | 48.7 KB, 41.8 dB | 28.1 KB, 37.1 dB | 16.0 KB, 32.5 dB | 4.4 KB |
| one camera picture 20 times, noise of 2 added to every sample | 10.9 KB, 41.0 dB | 5.2 KB at `qp` 24; 3.5 KB at `qp` 28 | | 4.6 KB at `qp` 24 |

In the last row the pictures after the key picture took 110 to 537 bytes at `qp` 20, 8 to 107 at 24 and 5 to 18 at 28. The uncompressed stream needs 31 KB for every key picture of that size. Code for the ESP32: 15.8 KB at `-O2`, which is how the kit builds this file, and 14.1 KB at `-Og`, as it builds the others (the object file of `h264e.c` alone, from the kit's compiler). Instructions for one macroblock on the computer (Arm, without vector instructions, counted by the system): 40,600 intra, 38,300 in a picture that pans, 7,300 in a still scene with the last picture kept and 2,900 without it. State: 1.9 KB besides the memory named in [video.md](video.md#h264-with-compression).

**Also not from the board:** the noise filter (`tnr`) on a computer, 30 December 2026, with pictures of 160 x 120 made there: a still scene with slopes, an edge and a thin line, Gaussian noise on every byte, 240 pictures measured after 60. The figures are the standard deviation of one byte over the pictures, as a mean over the bytes, and the shift of the mean.

| Noise in, Y and U/V | Out, Y | Out, U/V | Shift of the mean |
|---|---|---|---|
| 1.2 and 1.6 | 0.80 | 0.76 | under 0.01 |
| 1.3 and 1.75 | 0.85 | 0.81 | under 0.01 |
| 1.4 and 1.9 | 0.90 | 0.86 | under 0.01 |

A block that was 3, 5, 8, 12 or 30 counts brighter than a flat background for ten pictures left a trail in Y of 1.5, 1.9, 1.2, 0.1 and 0.1 counts in the first picture after it had gone, and 0.2 to 0.3 or less four pictures later. A step in brightness of 5 % lagged by 1.5 counts in the first picture and 0.2 in the fourth; 10 % by 0.4; 30 % passed at once. A level that moved by 1 or 2 counts without any noise was followed to the end within 20 pictures; with rounding to the nearest value in place of the filter's changing rounding it stayed 1.5 counts off for ever. The sensor's real noise is not Gaussian and has the tinted rows on top, so the camera's figures will differ.
