# esp32-netkit

A starter kit for network programs on the ESP32, in C, on ESP-IDF v6.0.3. One command installs the toolchain. After that you have small components for Wi-Fi, TLS, HTTP, WebSocket, HTTP/2, gRPC, protobuf and storage, and examples that use them.

The goal: write the program, not the plumbing. Toolchain setup, Wi-Fi reconnects, certificate checks and flash storage are done, behind short C interfaces. The protocol code is kept small, because the board has 2 MB of flash for the program here and about 217 KB of free memory once Wi-Fi is up.

## Quick start

You need an ESP32 DevKit V1, a USB cable that carries data, and a computer with macOS or Linux.

```bash
git clone https://github.com/AhmadAbdullah674/esp32-netkit
cd esp32-netkit
./setup.sh                # once; downloads more than 2 GB
./run.sh 01_hello         # build, flash, show the board's output (Ctrl+] exits)
./run.sh 04_wifi          # asks for the Wi-Fi name and password, then connects
```

The Wi-Fi name and password are typed into the board's console and stored on the board, where every other app finds them. They are never in the source code.

`./run.sh list` shows all apps, `./run.sh help` all commands (build, test, debug, sizes). `run.sh` finds the serial port by itself; to choose one, set `ESPPORT=/dev/...`. Without a board, `./run.sh <app> build` still builds any of them.

## What the code looks like

```c
#include <stdio.h>

#include "net_http.h"
#include "net_provision.h"
#include "net_socket.h"
#include "net_time.h"
#include "net_wifi.h"
#include "storage.h"

void app_main(void)
{
    char body[512];
    http_response_t resp;

    if (!storage_mount()) {
        return;
    }
    net_provision_serial(3000);         /* asks for the Wi-Fi name and password if none are stored */
    if (!net_wifi_connect(30000)) {
        printf("Wi-Fi: %s\n", net_wifi_last_error());
        return;
    }
    net_time_sync(10000);               /* TLS checks the dates of certificates */

    int n = http_get("https://example.com/status", body, sizeof(body), &resp);
    if (n < 0) {
        printf("failed: %s\n", net_last_error());
    } else {
        printf("status %d, %d bytes: %s\n", resp.status, n, body);
    }
}
```

For `https://` the board also needs the root certificate behind the server's certificate. For a public site, `tools/site_root.py` finds it, and `put-file` stores it on the board, once:

```bash
. ./env.sh
python tools/site_root.py example.com --out root.pem
./run.sh <app> put-file root.pem certs/root_ca.pem
```

[06_https_get](examples/06_https_get) shows the same with a test server on your computer.

## Your own program

Copy the example that is closest to it. For anything with Wi-Fi that is `04_wifi`, which also gives the main task enough stack:

```bash
mkdir apps/my_app
cp -R examples/04_wifi/CMakeLists.txt examples/04_wifi/sdkconfig.defaults examples/04_wifi/main apps/my_app/
# change the name in project(...) in apps/my_app/CMakeLists.txt
./run.sh my_app
```

`apps/my_app/main/CMakeLists.txt` lists the components that the app uses. For the program above:

```cmake
idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES storage net_wifi net_provision net_socket net_time net_http)
```

## Examples

Each has a README with the commands and the output to expect.

| Example | Shows |
|---|---|
| [01_hello](examples/01_hello) | the toolchain and the board work |
| [02_tasks](examples/02_tasks) | two tasks on two cores, a queue, a mutex |
| [03_storage](examples/03_storage) | settings and files that survive a reset |
| [04_wifi](examples/04_wifi) | joining a network and staying joined |
| [05_tcp_echo](examples/05_tcp_echo) | TCP and UDP sockets |
| [06_https_get](examples/06_https_get) | HTTP and HTTPS requests |
| [07_websocket](examples/07_websocket) | a WebSocket client over TLS |
| [08_http_server](examples/08_http_server) | the board as a web server, with a WebSocket |
| [09_http2](examples/09_http2) | HTTP/2 requests |
| [10_grpc](examples/10_grpc) | a gRPC call |
| [11_protobuf](examples/11_protobuf) | protobuf messages, no network |
| [12_cpp](examples/12_cpp) | an app in C++: a small web server |
| [13_ws_h2](examples/13_ws_h2) | three WebSockets on one TCP connection, for servers that support it |
| [14_camera_probe](examples/14_camera_probe) | is an Arducam Mini 2MP Plus wired correctly: both buses, one picture, a picture as YUYV and as JPEG, the fastest clocks |
| [camera_streamer](apps/camera_streamer) | a larger app: live H.264 video over HTTP (compressed by the kit's own encoder, which has not run on a board yet, or uncompressed, which has), from a test pattern, from frames sent by a computer, or from an Arducam Mini 2MP Plus camera, whose pictures it can also serve as they are: JPEGs as MJPEG, or uncompressed |

Examples 05, 06, 07, 09, 10 and 13 talk to a test server on your computer; `run.sh` has a command to start each one.

## Components

| Component | What it does |
|---|---|
| `osal` | tasks, queues, mutexes, time |
| `diag` | prints the free heap and the stack left in each task |
| `storage` | settings and files on LittleFS |
| `net_wifi` | WPA2 and WPA3 station, reconnects in the background, private MAC address |
| `net_provision` | Wi-Fi credentials, settings and files over the serial console |
| `net_socket` | DNS, TCP client and server, UDP, with timeouts |
| `net_time` | sets the clock from a time server |
| `net_tls` | TLS client and server on mbedTLS; certificate checks cannot be switched off |
| `net_http` | HTTP/1.1 client |
| `net_ws` | WebSocket client, and the framing for the server |
| `net_http_server` | HTTP/1.1 and WebSocket server, one task per connection |
| `net_http2` | HTTP/2 client, on nghttp2 |
| `net_grpc` | gRPC client, one request and one reply per call |
| `net_ws_h2` | several WebSockets on one TCP connection (WebSocket over HTTP/2) |
| `nghttp2`, `nanopb` | build files for the two libraries; `kit_proto()` turns `.proto` files into C during the build |
| `frame_src`, `h264e`, `h264_ipcm`, `fmp4`, `video`, `stream_http` | the parts of `camera_streamer`: frame sources, H.264 (compressed, and uncompressed) and MP4 writers, pipeline, HTTP output |

The interface of each is explained in its header, in `components/<name>/include/`.

## Size

Flash used by the HTTP client, WebSocket, HTTP server and TLS layer:

| | Flash |
|---|---|
| this kit: `net_http`, `net_ws`, `net_http_server`, `net_tls` | 12.9 KB |
| Espressif's `esp_http_client`, `esp_http_server`, `http_parser`, `esp-tls`, `tcp_transport` | 44.9 KB |

Measured on 17 December 2026 in the integration test firmware, with ESP-IDF v6.0 and the kit's default compiler settings. The comparison has not been repeated with v6.0.3, with which the kit's four components take 14.2 KB. mbedTLS (about 154 KB with v6.0.3) is needed by both and not counted. Espressif's components do more: redirects, authentication schemes and uploads of unknown length, for example. `./run.sh integration espressif` builds and runs the same tests with Espressif's code behind the kit's calls. More figures: [docs/measurements.md](docs/measurements.md).

## Limits

- **One tested board:** ESP32 DevKit V1 (ESP32-WROOM-32, 4 MB flash, no PSRAM). The ESP32-S3-DevKitC-1 builds but has not been tested. [docs/boards.md](docs/boards.md) shows how to add others.
- **Computer:** developed and tested on macOS. The scripts also handle Linux, and Windows through WSL2, but have not been tested there.
- **Secrets are stored unencrypted in flash:** anyone who holds the board can read the Wi-Fi password, keys and certificates.
- **TLS 1.2 only**, and no client certificates.
- **Memory limits the number of TLS connections:** an open one takes about 25 KB of heap, or about 3 KB with the setting in `tools/sdkconfig.many_tls`. Six busy ones have been tested with that setting; without it they run out of memory. The setting is for the kit's own TLS code only: a build with it stops if other code opens TLS connections ([docs/networking.md](docs/networking.md#the-build-check-for-dynamic-tls-buffers)).
- **No over-the-air updates**, and one app on the board at a time.
- 2.4 GHz Wi-Fi with a WPA2 or WPA3 password; open networks are refused.
- gRPC has no streaming calls; the HTTP clients do not follow redirects.

Ideas for later are in [LATER.md](LATER.md).

## Status

Early: interfaces may still change. All examples, every component except the camera driver (not written yet), and the video path with test frames have run on an ESP32 DevKit V1. All three test projects pass there; the last run was on 19 December 2026 with ESP-IDF v6.0.3 ([docs/testing.md](docs/testing.md#status-on-the-board)).

## Tests

The tests run on the ESP32; there is no build for the computer.

| Command | Tests | Needs |
|---|---|---|
| `./run.sh app_tests test` | 84; client and server are both on the board | the board (without stored Wi-Fi credentials, the Wi-Fi tests are skipped) |
| `./run.sh integration` | 70, the board against test servers on your computer; one of them has your computer check the board's server | the board and the computer on the same network |
| `./run.sh integration stress` | 72: the same and 2 stress tests, 3 HTTPS and 3 WSS connections at once | the same |
| `./run.sh internet` | 2, HTTPS requests to public web sites | internet access |

Each command exits with 0 when everything passed. See [docs/testing.md](docs/testing.md).

One test needs no board: `./run.sh integration tls-check` tests a check in the build, which stops a build with the setting in `tools/sdkconfig.many_tls` when code other than the kit's opens TLS connections.

## Documentation

- [docs/architecture.md](docs/architecture.md): how the parts fit together
- [docs/boards.md](docs/boards.md): choosing a board, adding one, and where pins go
- [docs/networking.md](docs/networking.md): what each network component does, and its limits
- [docs/websocket-sharing.md](docs/websocket-sharing.md): several WebSockets on one TCP connection
- [docs/measurements.md](docs/measurements.md): speed, memory and flash
- [docs/testing.md](docs/testing.md): the test projects and the servers behind them
- [docs/video.md](docs/video.md): the video path and the camera
- [ESP32_GUIDE.md](ESP32_GUIDE.md): command reference
- [AGENTS.md](AGENTS.md): for AI coding agents working in this repository
- [CONTRIBUTING.md](CONTRIBUTING.md): how to build, test and add things

## Licence

Apache-2.0, see [LICENSE](LICENSE). The program in `examples/01_hello` is Espressif's `hello_world` example, released under CC0-1.0.

`setup.sh` downloads the code below. None of it is in this repository, but parts of it end up in the firmware you build, so their licences apply when you distribute that firmware:

| | Version | Licence |
|---|---|---|
| [ESP-IDF](https://github.com/espressif/esp-idf) | v6.0.3 | Apache-2.0, with parts under other licences (FreeRTOS: MIT, lwIP: BSD, and more; listed in `esp-idf/docs/en/COPYRIGHT.rst`) |
| [esp_littlefs](https://github.com/joltwallet/esp_littlefs) | v1.23.4 | MIT |
| [littlefs](https://github.com/littlefs-project/littlefs) | the one inside esp_littlefs | BSD-3-Clause |
| [nghttp2](https://github.com/nghttp2/nghttp2) | v1.71.0 | MIT |
| [nanopb](https://github.com/nanopb/nanopb) | 0.4.9.3 | zlib |
