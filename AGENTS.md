# esp32-netkit: instructions for agents

esp32-netkit is a starter kit for networking apps on the ESP32: one setup command, then working components and examples for Wi-Fi, TCP/UDP, TLS, HTTP, WebSocket, HTTP/2, gRPC, protobuf and storage. It is pure C on ESP-IDF v6.0.3 (FreeRTOS). `apps/camera_streamer/` is the largest app built on it.

The only board the kit has been tested on is the ESP32 DevKit V1 (ESP32-D0WD-V3, 4 MB flash, no PSRAM). The ESP32-S3-DevKitC-1 builds.

## Layout

| Path | Content |
|---|---|
| `components/<name>/` | shared components, each with one public header in `include/` |
| `examples/NN_<name>/` | one small app per topic, each with a README that shows the expected output |
| `apps/<name>/` | larger apps; so far `camera_streamer`, a video app: frames, uncompressed H.264, fragmented MP4, HTTP |
| `app_tests/` | on-device Unity tests; `integration/` needs this computer as the other end, `internet/` uses public sites |
| `boards/<board>/` | flash size, configuration defaults and partition table of a board |
| `tools/` | `kit.cmake` (included by every app), configuration overlays, test servers, Python helpers |
| `docs/` | design decisions, protocols, measurements, testing, video |
| `esp-idf/`, `third_party/`, `.tools/`, `certs/` | made by scripts, git-ignored; do not edit or commit |

## Commands

```bash
./setup.sh                       # install ESP-IDF, toolchain, third-party code, Python environments
./setup.sh apply-patch           # only apply tools/patches/*.patch to ESP-IDF (setup.sh does it too)
. ./env.sh                       # put idf.py and the toolchain on PATH in this shell
./run.sh list                    # apps
./run.sh <app> build             # build only; needs no board
./run.sh <app> flash             # build and flash
./run.sh <app>                   # build, flash, open the serial monitor (Ctrl+] exits)
./run.sh <app> clean             # delete build output and the generated sdkconfig
./run.sh app_tests test          # on-device tests, exit code 0 = pass
./run.sh integration             # board against test servers on this computer
./run.sh integration stress      # the same plus the stress tests, with settings for many TLS connections
./run.sh integration tls-check   # no board: a build that must be refused is refused (see "Build configuration")
./run.sh internet                # board against public web sites
./analyze.sh <app> <command>     # what is in the binary; never touches the board
```

- `<app>` is a folder name under `examples/` or `apps/`, a path from the repo root (`app_tests`), or any path.
- `run.sh` and `analyze.sh` activate the environment themselves and have a `help` command. The full reference is [ESP32_GUIDE.md](ESP32_GUIDE.md).
- `BOARD=<name>` in front of either script selects a folder under `boards/`; the default is `devkit_v1`. Other boards build in `build_<name>/`.
- The serial port is found automatically; set `ESPPORT=/dev/...` if there are several. Only one program can hold it. `run.sh` commands that use the board take turns, also between worktrees: a second one waits up to `BOARD_WAIT` seconds (1800).
- `./run.sh <app>` and `./run.sh <app> monitor` do not end by themselves. In a script or an agent session, use `build`, `flash`, `test`, `integration` or `internet`.
- `erase` and `erase-data` delete what is stored on the board, including Wi-Fi credentials. Run them only when asked to.

## Splitting the work

Work in parallel by default. The board is the only part that has to be used in turn.

| Work | At the same time | Needs the board |
|---|---|---|
| Writing code, `./run.sh <app> build` | several, each in its own git worktree | no |
| `./analyze.sh`, `./run.sh integration tls-check`, documentation, review, research | several | no |
| `flash`, `test`, `integration`, `internet`, `video-check`, board settings | **one** | yes |

- **Agree on the public header first.** After that the component, its tests and its example can be written at the same time.
- **Give board work to the agent `board`** ([.claude/agents/board.md](.claude/agents/board.md)), with the path of the worktree to test. It flashes, tests and reports, and does not edit. Use one at a time. Go on with work that does not need the result, but leave the files of that worktree alone until it has reported.
- **Commit in the worktree before handing it over,** so that the result belongs to a known state. After merging several branches, run the tests again on the merged code.
- **Files that many changes touch** (`app_tests/main/CMakeLists.txt`, `README.md`, `ESP32_GUIDE.md`, `setup.sh`, `tools/kit.cmake`) are edited by the main session, not by several agents at once.
- **Worktrees made by Claude Code** link `esp-idf/`, `third_party/`, `.tools/` and `certs/` to the main checkout (`.claude/settings.json`). Do not run `setup.sh` in one: it would change them for everybody. The first build in a worktree is a full build, so make a small change without one.
- **Run builds and board commands in the background,** and answer the user's questions while they run.

## Layering rules

1. **Portable core:** `h264_ipcm`, `fmp4` and `video` are pure C without operating system or ESP-IDF calls. Keep them that way.
2. **Port layer:** `osal.h`, `net_socket.h`, `storage.h`, `net_wifi.h` and `frame_src.h` hide the platform. ESP-IDF, FreeRTOS and lwIP headers belong in the `.c` files behind them, not in public headers. `net_tls` uses mbedTLS directly.
3. **Protocols:** `net_http`, `net_ws`, `net_http_server`, `net_http2`, `net_grpc` and `net_ws_h2` run on `net_conn` (one connection type for plain TCP and TLS).
4. **Apps** call the kit's headers, not `xTaskCreate` or `esp_*` functions. `examples/01_hello`, which is Espressif's own example, is the exception.

Small size in flash and RAM comes before completeness. Put a feature that is left out in [LATER.md](LATER.md).

The `*_esp.c` files put Espressif's implementations behind the same calls. They are a reference for comparison, not a product: do not spend time on failures that appear only there. If the comparison shows something our own code handles badly, fix our own code.

## Coding rules

- Components and examples are C only, except `examples/12_cpp`, which shows an app in C++. A user's own app may be C++, so keep the `extern "C"` guard in every public header and nothing in it that C++ does not accept.
- 4-space indentation, opening brace of a function on its own line. Follow the file you are in.
- New source files, scripts and build files start with the two SPDX lines the others have (Apache-2.0). Code from another project keeps its own notice.
- A public header starts with a comment that says what the component does and shows typical use. Every function has a short comment in plain words, including what it returns on failure.
- Calls that can fail return `bool`, `NULL` or a negative number. The reason is a plain sentence from `net_last_error()` (network components) or the component's own `..._last_error()`.
- Every network call takes a timeout in milliseconds. Nothing may block for ever.
- Prefix public names with the component's prefix, as in `storage_write()` or `http2_client_open()`.
- Each small network write becomes its own packet, because `TCP_NODELAY` is set on every connection. Write in pieces of sensible size.
- Text in comments and documentation is plain English in full sentences. State figures with the conditions they were measured under, and mark estimates as estimates.

## Script rules

- Shell scripts must run on bash 3.2 and BSD tools, which is what macOS ships: no associative arrays, no `mapfile`, no `${x,,}`, no `sed -i` without a suffix, no `strtonum` in awk. Use Python for real parsing.
- Scripts in `tools/` run in ESP-IDF's Python environment. `h2_server.py`, `grpc_server.py`, `proto_decode.py` and nanopb's generator run in `.tools/kit_env`, because ESP-IDF holds `protobuf` at an old version.
- Third-party code is pinned in `THIRD_PARTY` in `setup.sh` and fetched into `third_party/`. Builds download nothing, and the ESP-IDF component manager is not used for it.
- Corrections to ESP-IDF that the pinned version lacks are patch files in `tools/patches/`, each with its reason in its first lines. `setup.sh` applies them to `esp-idf/` on every run and stops if one does not fit. Never edit `esp-idf/` by hand. When `IDF_VERSION` changes, check each patch: delete it if ESP-IDF has the correction, otherwise make it fit.

## Build configuration

- Every app's `CMakeLists.txt` includes `tools/kit.cmake` before ESP-IDF's `project.cmake` and sets `MINIMAL_BUILD`, so only required components are built.
- Defaults are stacked, later files win: `tools/sdkconfig.kit`, `boards/<board>/sdkconfig.defaults`, the app's `sdkconfig.defaults`, then the overlay of a special build (`tools/sdkconfig.debug`, `.many_tls` or `.espressif`).
- `sdkconfig` is generated and git-ignored. After changing any defaults file, run `./run.sh <app> clean`.
- `.proto` files are turned into C by the build through `kit_proto()`. Never commit `*.pb.c` or `*.pb.h`.
- With `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y` (the line in `tools/sdkconfig.many_tls`) only `net_tls` may open TLS sessions, because only `net_tls` guards against that option's fault on the receive side in the pinned ESP-IDF. The fault on the send side is corrected by `tools/patches/esp-idf-mbedtls-dynamic-send-buffer.patch`; a build with the option stops if the ESP-IDF in use does not have it. `tools/kit.cmake` adds a check to every build with the option (`tools/kit_tls_check.cmake`, `tools/tls_users.py`): the build stops with `ERROR: TLS check failed ...` and deletes the firmware if other code is linked that opens TLS sessions. That is esp-tls and everything on it (`esp_http_client`, `esp_https_server`, `esp_websocket_client`, MQTT), the `*_esp.c` variants, an app's own `mbedtls_ssl_setup()`, and enterprise Wi-Fi. The way out is to switch the option off or to use the kit's TLS components only. There is no switch to skip the check; do not add one. Details: [docs/networking.md](docs/networking.md#the-build-check-for-dynamic-tls-buffers).

## Adding things

[CONTRIBUTING.md](CONTRIBUTING.md) has the short version for people.

- **An app or example:** use the skill [new-app](.claude/skills/new-app/SKILL.md). An example has under about 100 lines of user code where possible and a README with output captured from a board.
- **A component:** use the skill [add-component](.claude/skills/add-component/SKILL.md). It comes with tests in `app_tests` and, if it is something users call, an example.
- **A board:** add `boards/<name>/sdkconfig.defaults` and `partitions.csv`, as described in [docs/boards.md](docs/boards.md). Keep settings that belong to a board out of the apps.

## Testing

- Tests run on the ESP32 only. There is no host build, and a passing build is not a passing test. If no board is attached, build the affected apps and say plainly that nothing was run on hardware.
- One exception adds to that and replaces nothing: after a change to `components/h264e` or to the video pipeline, run `python3 tools/h264e_check.py` and `python3 tools/h264e_pipeline_check.py`. They build the encoder for the computer and decode its streams with ffmpeg, which must show the pictures the encoder expects. If a stream changes on purpose, renew the checksums in `app_tests/main/test_h264e.c` only after both pass.
- Put a test in `app_tests/main/test_<component>.c`. Network code is tested there against a server on the board itself, through 127.0.0.1. Put a test in `app_tests/integration/` only if it cannot work that way.
- A change to a component is done when `./run.sh app_tests test` passes; a change to a network component also needs `./run.sh integration`.
- After a change to `tools/kit.cmake`, `tools/kit_tls_check.cmake`, `tools/tls_users.py` or the TLS components (`net_tls`, the `*_esp.c` variants), run `./run.sh integration tls-check`. It needs no board and passes only if the forbidden build is stopped by the check and leaves no firmware.
- The test servers of an integration run use the ports 7777 to 7796; `tools/test_server.py` has 7781 to 7785 and 7790 to 7796. A new mode of that server takes the next free offset: in `tools/test_server.py` (raise `LAST` too), in `app_tests/integration/main/live.h` (the value there is 4 higher, because the echo server's ports come first), and in the port table of [docs/testing.md](docs/testing.md).
- The steps and what to do when a run fails are in the skill [test-on-board](.claude/skills/test-on-board/SKILL.md). Details are in [docs/testing.md](docs/testing.md), including which parts have run on hardware.
- For questions of size, use the skill [analyze-size](.claude/skills/analyze-size/SKILL.md).

## Never commit

- `wifi-cred*` (Wi-Fi name and password). Do not open or print these files either; `./run.sh <app> wifi-set` passes them to the board.
- `certs/` and any other private key. `app_tests/internet/root_ca.pem` is a public root certificate and is meant to be in git.
- `sdkconfig`, `build*/`, `esp-idf/`, `third_party/`, `.tools/`, generated protobuf files.
- Personal data in documentation or captured output: MAC addresses, network names, home folder paths. Write `192.168.x.x` for addresses.

## Hardware limits to remember

- No PSRAM. With Wi-Fi connected about 217 KB of heap are free and the largest block is 110 KB. One TLS connection takes about 25 KB, or about 3 KB while idle with the setting in `tools/sdkconfig.many_tls`. Six busy ones run out of memory without that setting.
- The app partition is 2 MB. There is one app per board and no over-the-air update.
- TLS needs the clock (`net_time_sync()`) and a root certificate in storage. There is no switch to skip certificate checks; do not add one.
- GPIO 6 to 11 belong to the flash chip, 34 to 39 are inputs only, and ADC2 does not work while Wi-Fi is on.

## Where to read more

| Question | File |
|---|---|
| Choosing and adding boards, pins | [docs/boards.md](docs/boards.md) |
| Why is it built this way? Flash layout, components | [docs/architecture.md](docs/architecture.md) |
| Wi-Fi, TLS, HTTP, HTTP/2, gRPC, protobuf: behaviour and limits | [docs/networking.md](docs/networking.md) |
| Several WebSockets on one TCP connection | [docs/websocket-sharing.md](docs/websocket-sharing.md) |
| Speed, flash and RAM figures | [docs/measurements.md](docs/measurements.md) |
| Test projects, test servers, certificates, status on hardware | [docs/testing.md](docs/testing.md) |
| H.264, MP4, the video pipeline, camera wiring | [docs/video.md](docs/video.md) |
| All commands, ESP-IDF basics, debugging | [ESP32_GUIDE.md](ESP32_GUIDE.md) |
| Deferred work | [LATER.md](LATER.md) |
