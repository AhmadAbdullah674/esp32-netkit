# Architecture and design decisions

This page says how the kit is put together and why. Protocol details are in [networking.md](networking.md), figures in [measurements.md](measurements.md).

## Platform

- **ESP-IDF v6.0.3 with FreeRTOS, in C.** Arduino is not used. Zephyr was considered and rejected for this board: its ESP32 camera driver (`video_esp32_dvp`) is for the LCD_CAM peripheral of the ESP32-S3 and later and not for the original ESP32, it receives Wi-Fi fixes later than ESP-IDF, and its memory tuning is different. Bare metal and Rust (esp-hal, esp-radio) were rejected because the Wi-Fi library needs an RTOS anyway and neither has a camera driver for the original ESP32's I2S peripheral.
- **v6.0.3 and not v6.0, for mbedTLS.** v6.0 comes with mbedTLS 4.0.0 and v6.0.3 with mbedTLS 4.1.1, which corrects errors in code that runs on every TLS connection. Three of them: a certificate with a malformed `basicConstraints` extension could be read as the certificate of a certificate authority (CVE-2026-49300); the TLS 1.2 client accepted a key exchange signed with a signature algorithm that it had ruled out (CVE-2026-25834); and an error while the handshake's hash was worked out for the master secret could be ignored, so that the handshake went on (CVE-2026-50581). The full list is in `esp-idf/components/mbedtls/mbedtls/ChangeLog`. v6.2 exists only as a beta and is not used; [LATER.md](../LATER.md) has the move to it.
- **ESP-IDF is not a git submodule.** `setup.sh` clones the pinned tag (`IDF_VERSION`) into `esp-idf/`, so a zip download of the repo works too.
- **ESP-IDF is used as released, except for the patches in `tools/patches/`.** There is one, for a fault of `CONFIG_MBEDTLS_DYNAMIC_BUFFER` that no release has corrected ([networking.md](networking.md#getting-more-memory-or-speed)). `setup.sh` applies the patches after the clone; a patch file says in its first lines why it is there and when it can go.
- **Third-party code is fetched by `setup.sh`** into `third_party/` at the tags listed in `THIRD_PARTY`. Nothing is downloaded during a build, and the component manager is not used.
- **Boards are folders under `boards/`** with a configuration and a partition table. Only the DevKit V1 has been tested. See [boards.md](boards.md).
- **One app on a board at a time.** There is a single app partition and no slot for over-the-air updates.
- **Compactness before completeness.** Flash and RAM decide which protocol features are in. What was left out is listed in [LATER.md](../LATER.md).

## Layers

1. **Portable core:** pure C without operating system or ESP-IDF calls (`h264_ipcm`, `h264e`, `fmp4`, `video`).
2. **Port layer:** one header for each part of the platform, with ESP-IDF as the only implementation: `osal.h` (tasks with core pinning, mutexes, queues, time), `net_socket.h` (DNS, TCP, UDP), `storage.h` (settings and files), `net_wifi.h`, `frame_src.h`. mbedTLS is used directly, behind `net_tls.h`.
3. **Protocols** on top of `net_conn`, one connection type for plain TCP and TLS (open, accept, send, receive, close).
4. **Apps** call only these headers and never `xTaskCreate` or `esp_*` functions directly.

## Components

| Component | Main calls | What it hides |
|---|---|---|
| `osal` | `osal_task_create()`, `osal_mutex_*()`, `osal_queue_*()`, `osal_time_ms()` | FreeRTOS |
| `diag` | `diag_print()` | heap and stack figures of all tasks |
| `storage` | `storage_kv_get()` / `storage_kv_set()`, `storage_read_text()`, `storage_write()` | LittleFS, partitions |
| `net_wifi` | `net_wifi_connect()` | events, reconnecting, credentials, MAC address |
| `net_provision` | `net_provision_serial()` | entering settings and files over the serial line |
| `net_socket` | `net_tcp_connect()`, `net_udp_open()`, `net_resolve()` | lwIP; adds a timeout to every call |
| `net_time` | `net_time_sync()` | SNTP |
| `net_tls` | `net_tls_open()`, `net_conn_open_alpn()` | mbedTLS set-up, root certificate, server name |
| `net_http` | `http_get()`, `http_post()`, `http_client_*()` | HTTP/1.1 client |
| `net_ws` | `ws_connect()`, `ws_send_text()`, `ws_send_binary()`, `ws_recv()` | WebSocket handshake and framing |
| `net_http_server` | `http_server_start()` with a route table, `http_reply()`, `http_req_websocket()` | HTTP/1.1 and WebSocket server, one task for each connection |
| `net_http2` | `http2_get()`, `http2_post()`, `http2_client_*()` | HTTP/2 client on nghttp2, ALPN |
| `net_grpc` | `grpc_open()`, `grpc_call()` | unary gRPC: message framing, deadline, status from trailers |
| `net_ws_h2` | `ws_h2_open()`, `ws_h2_connect()`, `ws_h2_wait()` | several WebSockets on one HTTP/2 connection: streams, flow control, the receiving task |
| `nghttp2`, `nanopb` | (libraries) | how to build the code in `third_party/` |
| `arducam` | `arducam_open()`, `arducam_check_chip()`, `arducam_sensor_id()`, `arducam_capture()`, `arducam_fifo_read()` | the Arducam Mini 2MP Plus camera board: OV2640 over I2C, ArduChip and its FIFO over SPI; pictures as YUYV or JPEG |
| `cam3a` | `cam3a_begin()`, `cam3a_feed()`, `cam3a_end()`, `cam3a_ae_step()` | white balance worked out from YUYV pictures as their bytes pass: it looks at 600 pixels of each, counts the bright ones that are nearly without colour, and gives the red and blue gains to write to the sensor. Also the rules for an exposure that lasts whole flickers of the lamps, from the sensor's gain alone. Portable C, 80 bytes of state for the white balance, no allocation. `arducam` uses it |
| `tnr` | `tnr_init()`, `tnr_begin()`, `tnr_feed()` | less noise in YUYV pictures: each byte is mixed with the same byte of the picture before, in place, as the bytes pass. Portable C, no allocation; the caller gives it memory for one picture. `arducam` uses it for pictures up to 160 x 120 |
| `frame_src` | `frame_src_synth()`, `frame_src_http()`, `frame_src_camera()` | where frames come from: a test pattern, a computer, the Arducam |
| `h264_ipcm` | `h264_slice_head()`, `h264_mb_gap()`, `h264_key_picture_size()` | the bits of an uncompressed H.264 stream |
| `h264e` | `h264e_init()`, `h264e_begin()`, `h264e_rows()`, `h264e_end()` | an H.264 encoder that compresses: Baseline, Intra 16x16, differences from the last picture without a search for motion, CAVLC. Portable C, no allocation; the caller gives it its memory. Checked against ffmpeg on a computer, not yet run on a board ([video.md](video.md#h264-with-compression)) |
| `fmp4` | `fmp4_init_segment()`, `fmp4_fragment_head()` | MP4 boxes |
| `video` | `video_pipeline_create()`, `video_pipeline_step()`, `video_sink_t` | frames to stream; full picture or changes |
| `stream_http` | `stream_http_sink()`, `stream_http_handler()` | serving the stream to players |

## Flash layout

This is the DevKit V1's partition table, `boards/devkit_v1/partitions.csv`.

| Partition | Offset | Size | Holds |
|---|---|---|---|
| `nvs` | `0x9000` | 24 KB | data the Wi-Fi driver keeps for itself |
| `phy_init` | `0xF000` | 4 KB | radio calibration defaults |
| `factory` | `0x10000` | 2 MB | the app |
| `app_data` | `0x210000` | 1.9 MB | LittleFS, mounted at `/data` |
| `coredump` | `0x3F0000` | 64 KB | reserved for crash dumps, not enabled |

Everything an app stores is a file in `app_data`, not data at a raw offset and not an NVS entry:

- settings under `kv/`, through `storage_kv_*()`;
- Wi-Fi credentials in the settings `wifi.ssid` and `wifi.pass`, entered over the serial line and never in source code;
- certificates and keys under `certs/`, with their names as macros in `storage.h`.

This data is not encrypted at present. Anyone who holds the board can read it out.

## Build system

- Each app includes `tools/kit.cmake` before ESP-IDF's `project.cmake`. It adds `components/` and LittleFS from `third_party/`, and stacks the configuration defaults: `tools/sdkconfig.kit` (all apps), `boards/<BOARD>/sdkconfig.defaults`, the app's `sdkconfig.defaults`, then one more file for special builds: `tools/sdkconfig.debug` (debug builds), `tools/sdkconfig.many_tls` and `tools/sdkconfig.heap_check` (`./run.sh integration stress`) or `tools/sdkconfig.espressif` (the comparison builds).
- With `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y`, `tools/kit.cmake` also adds a step right after linking (`tools/kit_tls_check.cmake`): `tools/tls_users.py` reads the app's map file, and the build stops, without firmware, if code other than `net_tls` opens TLS sessions. The step is set up there and not in a component, so that it also applies to an app that does not use `net_tls`. Without the option nothing is added. See [networking.md](networking.md#the-build-check-for-dynamic-tls-buffers).
- Apps use ESP-IDF's `MINIMAL_BUILD`, so only `main` and what it requires is built. For that reason a debug build needs the app to require `diag` or `esp_gdbstub`.
- `littlefs` is an ESP-IDF component as it comes and is listed in `KIT_THIRD_PARTY`. `nghttp2` and `nanopb` are plain C libraries: `components/nghttp2/CMakeLists.txt` and `components/nanopb/CMakeLists.txt` say how to build them, and look for the sources only when an app requires them. Apps without HTTP/2 or protobuf build without them. Only `littlefs` is cloned with its submodules.
- nghttp2 is built with `-Os` and without assertion texts, whatever the app's settings are. It is not patched.

### Protobuf

An app states that it uses protobuf in the `CMakeLists.txt` of its component, with `PRIV_REQUIRES nanopb` and `kit_proto("x.proto")` (`tools/kit_proto.cmake`). The build runs nanopb's generator into `build/proto/<component>/` and compiles the result into the component. An `.options` file next to the `.proto` file is picked up.

The generated C files are not kept in git, for three reasons: they always match the pinned nanopb and the `.proto` file, users edit only the `.proto` file, and apps that do not ask for it never run the generator. The statement is in the app's build file, and not an option of `run.sh`, because it is then kept with the app and cannot be forgotten.

### The second Python environment

`setup.sh` makes `.tools/kit_env` with the packages pinned in `KIT_ENV_PACKAGES` (`grpcio`, `grpcio-tools`, `protobuf`, `h2`). nanopb's generator, `tools/h2_server.py`, `tools/grpc_server.py` and `tools/proto_decode.py` run in it. ESP-IDF's own environment cannot hold them: its constraints file limits `protobuf` to 3.20.1, which current `grpcio-tools` does not work with. If this step fails, `setup.sh` prints a warning and goes on.

`tools/integration.py` runs in ESP-IDF's environment and starts the two servers as child programs through `tools/kit_env.py`. A server started with `--child` ends when its parent does.

## Hand-written protocols and Espressif's

HTTP/1.1 and WebSocket, client and server, are written by hand on sockets and mbedTLS, for size. HTTP/2 uses nghttp2 and protobuf uses nanopb, because those protocols are too large to write again; the gRPC layer on top is thin.

Three Kconfig switches put Espressif's code behind the same calls. They are independent of each other, and the hand-written code is the default:

| Switch | Espressif code | File |
|---|---|---|
| `NET_HTTP_IMPL_ESPRESSIF` | `esp_http_client` | `components/net_http/net_http_esp.c` |
| `NET_WS_IMPL_ESPRESSIF` | `esp_transport_ws` (client; the server side keeps the kit's framing) | `components/net_ws/net_ws_esp.c` |
| `NET_HTTP_SERVER_IMPL_ESPRESSIF` | `esp_http_server`, `esp_https_server`, one task for each request through `httpd_req_async_handler_begin` | `components/net_http_server/net_http_server_esp.c` |

`./run.sh integration espressif` switches all three on, builds into `build_espressif/` and runs the same live tests. Differences in behaviour are listed in the Kconfig help of each component.

The variants open TLS connections through Espressif's esp-tls and not through `net_tls`. They can therefore not be combined with `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y`: such a build is stopped ([networking.md](networking.md#the-build-check-for-dynamic-tls-buffers)).

**The variants are a reference, not a product.** Failures that appear only there are not worked on. The comparison is used to find what Espressif's code handles and the kit's code does not. Three faults in the kit's code were found and fixed that way:

- a full URL for another server on an open client was sent to the old server;
- a HEAD request on a chunked reply sent the chunk terminator;
- half a request followed by silence had no answer, and now gets status 408.

Known failures of the variants are in [testing.md](testing.md#espressif-variants).

## Scripts

- `./setup.sh [targets]` installs everything and can be run again. `. ./env.sh` activates the environment in a shell.
- `./run.sh <app> [command]` wraps everything that needs the board, and building. `./analyze.sh <app> <command>` looks at the result of a build and needs no board.
- The scripts run on macOS bash 3.2 and BSD awk. Parsing beyond that is done in Python.
- If a Homebrew clang comes first on the PATH on macOS, it may not link against the system's SDK when pyenv builds a Python. `setup.sh` therefore builds with `CC=/usr/bin/clang`.
- Debug builds use GDB over the serial line. JTAG shares GPIO 13 and 14 with the camera wiring, so the two cannot be used together.
