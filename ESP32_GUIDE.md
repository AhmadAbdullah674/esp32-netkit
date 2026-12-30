# ESP32 DevKit V1 + ESP-IDF v6.0.3: setup and command reference

Board: ESP32 DevKit V1 (ESP32-D0WD-V3, rev v3.1, dual core 240 MHz, Wi-Fi + BT, 4 MB flash, 40 MHz crystal)
Serial port: `/dev/tty.usbserial-0001` in the commands below (CP210x USB-UART on macOS). Yours may have another name; on Linux it is usually `/dev/ttyUSB0`.

Why things are built this way, and measured figures, are in [docs/](docs/).

## Repo layout

```
esp32-netkit/
├── esp-idf/           # ESP-IDF v6.0.3 clone (git-ignored)
├── setup.sh           # one-command install
├── env.sh             # source in every new terminal
├── components/        # shared components: osal, diag, storage, net_wifi, net_provision, net_socket,
│                      #   net_time, net_tls, net_http, net_ws, net_http_server, net_http2, net_grpc,
│                      #   net_ws_h2 (several WebSockets on one connection),
│                      #   video (frame_src, h264_ipcm, fmp4, video, stream_http),
│                      #   and how to build the libraries nghttp2 and nanopb
├── examples/          # 01_hello ... 08_http_server, 09_http2, 10_grpc, 11_protobuf, 12_cpp, 13_ws_h2, 14_camera_probe
├── apps/              # larger apps. camera_streamer: frames -> H.264 -> MP4 -> HTTP (see its README.md)
├── boards/            # chip, flash size and partition table of each board (docs/boards.md)
├── third_party/       # pinned external code fetched by setup.sh: littlefs, nghttp2, nanopb (git-ignored)
├── .tools/            # made by setup.sh: the chosen Python, and kit_env (Python packages for the
│                      #   protobuf generator and the HTTP/2 and gRPC test servers) (git-ignored)
├── tools/             # kit.cmake, debug config, script helpers, test servers
├── docs/              # architecture, networking, measurements, testing, video
├── AGENTS.md          # instructions for AI coding agents (CLAUDE.md includes it)
├── .claude/skills/    # step-by-step tasks for those agents
├── LATER.md           # deferred features
├── app_tests/         # on-device tests for the components
│   ├── integration/   # tests that need this computer as the other end
│   └── internet/      # tests against public web sites (HTTPS to google.com)
└── ESP32_GUIDE.md     # this file
```

Toolchains, OpenOCD, GDB and the IDF Python venv live in `~/.espressif/` (outside the repo).

---

## 1. One-time setup

```bash
./setup.sh            # Python check, ESP-IDF v6.0.3 clone, esp32 toolchain
./setup.sh esp32,esp32s3   # more chips; choosing and adding boards: docs/boards.md
./setup.sh apply-patch     # only apply the kit's corrections to ESP-IDF (tools/patches/); setup.sh does it too
```

The script is safe to run again. The manual steps it performs are below, for reference.

Two more things it does, with nothing to do by hand:

- It fetches the third-party code at fixed versions into `third_party/`: LittleFS, nghttp2 (HTTP/2) and nanopb (protobuf). Builds never download anything.
- It makes a second, small Python environment, `.tools/kit_env`, with the packages that nanopb's generator and the HTTP/2 and gRPC test servers need (`grpcio`, `grpcio-tools`, `protobuf`, `h2`). They cannot go into ESP-IDF's own environment, which holds protobuf at an old version. If this step fails, the script says so and carries on: only apps with `.proto` files need it to build (`10_grpc`, `11_protobuf` and the two test projects), and the HTTP/2 and gRPC test servers to run.

### Python via pyenv
ESP-IDF v6.0.3 needs Python >= 3.10. macOS ships 3.9, so Python comes from pyenv. `setup.sh` finds an installed version by itself and remembers it for the kit; the commands below are for installing one by hand.

```bash
brew install pyenv
# A Homebrew clang on PATH may not link against the macOS SDK
# ("ld: library 'System' not found"), so build Python with Apple's clang:
env -u LDFLAGS -u CPPFLAGS CC=/usr/bin/clang SDKROOT=$(xcrun --show-sdk-path) pyenv install 3.12
```

Add pyenv to your shell if not already there (`~/.zshrc` or `~/.bash_profile`):
```bash
export PYENV_ROOT="$HOME/.pyenv"
export PATH="$PYENV_ROOT/shims:$PATH"
eval "$(pyenv init -)"
```

### Clone and install ESP-IDF v6.0.3
```bash
cd ~/esp32-netkit
git clone -b v6.0.3 --depth 1 --recursive --shallow-submodules https://github.com/espressif/esp-idf.git esp-idf
cd esp-idf
./install.sh esp32          # installs xtensa toolchain, openocd-esp32, gdb, python venv into ~/.espressif
```

To add other chips later: `./install.sh esp32,esp32s3,esp32c3`.

---

## 2. Every new terminal: activate the environment

```bash
cd ~/esp32-netkit
. ./env.sh
```

`env.sh` puts the Python chosen by `setup.sh` first on PATH, then sources `esp-idf/export.sh`.

Optional alias for your shell rc:
```bash
alias get_idf='. $HOME/esp32-netkit/env.sh'
```

After this, `idf.py`, `xtensa-esp32-elf-gcc`, `openocd`, `xtensa-esp32-elf-gdb` and `python -m esptool` are on PATH.

---

## 3. The short way: `run.sh`

`run.sh` wraps the commands in the sections below, activates the environment itself and finds the serial port (override with `ESPPORT=/dev/...`).

| Task | Command |
|---|---|
| List apps | `./run.sh list` |
| Build, flash, monitor | `./run.sh 02_tasks` |
| Build only / flash only / monitor only | `./run.sh 02_tasks build` / `flash` / `monitor` |
| Binary size and RAM use, room left in the app partition | `./run.sh 02_tasks size` |
| Size per component and per source file | `./run.sh 02_tasks size-detail` |
| Debug build with GDB over the serial cable | `./run.sh 02_tasks debug` |
| Stop a board that runs a debug build and attach GDB to it (reset the board afterwards) | `./run.sh 02_tasks gdb` |
| GDB command cheat sheet | `./run.sh 02_tasks tasks-help` |
| Decode crash addresses to file:line | `./run.sh 02_tasks decode 0x400d1234 0x400d5678` |
| Run the on-device tests, exit code 0 = pass | `./run.sh app_tests test` |
| Store Wi-Fi name and password on the board from `wifi-cred.txt` | `./run.sh 04_wifi wifi-set` |
| Store any setting on the board | `./run.sh 05_tcp_echo set KEY VALUE` |
| Store this computer's address on the board (`echo.host`, `test.host`) | `./run.sh 05_tcp_echo set-host` |
| Copy a file from this computer into the board's storage | `./run.sh 06_https_get put-file certs/root_ca.pem certs/root_ca.pem` |
| Run the TCP/UDP echo server on this computer | `./run.sh 05_tcp_echo echo-server` |
| Run the HTTP/HTTPS/WebSocket test server on this computer | `./run.sh 06_https_get test-server` |
| Run the HTTP/2 test server on this computer (ports 7786, 7787) | `./run.sh 09_http2 h2-server` |
| Run the gRPC test server on this computer (ports 7788, 7789) | `./run.sh 10_grpc grpc-server` |
| Make the C files of an app's `.proto` files without compiling | `./run.sh 11_protobuf proto` |
| Run nanopb's generator on any `.proto` file | `./run.sh 11_protobuf proto path/to/file.proto` |
| Show what encoded protobuf bytes contain | `./run.sh 11_protobuf proto-decode main/sensor.proto demo.Reading 0801...` |
| Run the integration tests (board against this computer) | `./run.sh integration` |
| The same with the stress tests (3 HTTPS and 3 WSS connections at once) | `./run.sh integration stress` |
| Test the build check for dynamic TLS buffers (needs no board) | `./run.sh integration tls-check` |
| Run the tests against public web sites | `./run.sh internet` |
| Edit configuration | `./run.sh 02_tasks menuconfig` |
| Delete build output | `./run.sh 02_tasks clean` |
| Erase only stored files and settings (asks first) | `./run.sh 03_storage erase-data` |
| Erase the whole flash (asks first) | `./run.sh 02_tasks erase` |

### Debug builds
`./run.sh <app> debug` builds into `build_debug/` with the settings in `tools/sdkconfig.debug`, so the normal build is untouched:
- GDB stub on the serial port: **Ctrl+C in the monitor stops the program and opens GDB**; a crash opens GDB at the faulting line. No JTAG probe needed.
- `-Og` optimisation, so stepping and variables are accurate.
- Stack overflow detection (canary, compiler stack protector, watchpoint at stack end) and light heap poisoning.

The app must use the `diag` component (or list `esp_gdbstub` in `PRIV_REQUIRES`), otherwise GDB support is not built; `run.sh` reports that.

Only one program can hold the serial port. Close minicom, screen or another monitor before flashing; `run.sh` names the program holding the port. `run.sh` commands that use the board take turns, also when they are started from different copies or git worktrees of the repo: a second one builds, then waits up to 1800 s for the first to end (`BOARD_WAIT=<seconds>` changes that). It does not wait for a monitor or GDB, which do not end by themselves.

## 3a. Build-time analysis: `analyze.sh`

Inspects what the build produced. It never touches the board, and rebuilds first so results match the current source. Add `BUILD=build_debug` in front to inspect the debug build.

| Question | Command |
|---|---|
| How big is the binary, and how much flash/RAM is left? | `./analyze.sh 02_tasks size` |
| Which components and files take the space? | `./analyze.sh 02_tasks size-detail` |
| Which functions and variables are largest? | `./analyze.sh 02_tasks symbols 30` |
| Only those from my file / matching a name | `./analyze.sh 02_tasks symbols 30 main.c` |
| What sections does the ELF have? | `./analyze.sh 02_tasks sections` |
| What did my change cost? | `./analyze.sh 02_tasks size-save`, edit, then `size-diff` |
| Assembly of one function, with the C source | `./analyze.sh 02_tasks asm producer` |
| Assembly of a whole source file | `./analyze.sh 02_tasks asm-file main.c` |
| Where does a symbol live (address, size, RAM or flash)? | `./analyze.sh 02_tasks where s_shared_count` |
| Which functions use the most stack per call? | `./analyze.sh 02_tasks stack 25` |
| What does a function call? | `./analyze.sh 02_tasks calls producer` |
| Which text constants are in the binary? | `./analyze.sh 02_tasks strings consumer` |
| Which config options are active? | `./analyze.sh 02_tasks config gdbstub` |
| Exact compiler flags for a file | `./analyze.sh 02_tasks flags main.c` |
| Which components are linked in? | `./analyze.sh 02_tasks components` |

Notes:
- `asm` reports nothing for a function the compiler inlined or removed; `symbols 20 <name>` shows whether it exists.
- `stack` is each function's own frame only. For the real worst case of a task, use the `stack_free` figure printed by `diag` at run time.
- `size-diff` may show a constant +64 bytes in `libesp_hw_support.a` (RTC reserved memory counted on one side only); ignore it.
- Other files worth opening directly: `build/<app>.map` (linker map: why each object was pulled in) and `build/compile_commands.json` (for clangd or other editors).

## 3b. Build / flash / monitor with `idf.py`

Run from inside a project directory (e.g. `examples/02_tasks/`). Port shortcut:
```bash
export ESPPORT=/dev/tty.usbserial-0001   # then -p can be omitted
export ESPBAUD=460800                    # flash baud (optional)
```

| Task | Command |
|---|---|
| Set target chip (once per project, wipes sdkconfig) | `idf.py set-target esp32` |
| Build | `idf.py build` |
| Flash everything (bootloader + partition table + app) | `idf.py -p /dev/tty.usbserial-0001 flash` |
| Flash app only (faster) | `idf.py -p /dev/tty.usbserial-0001 app-flash` |
| Serial monitor | `idf.py -p /dev/tty.usbserial-0001 monitor` |
| Build + flash + monitor in one go | `idf.py -p /dev/tty.usbserial-0001 flash monitor` |
| Erase the whole flash (including stored files and Wi-Fi credentials) | `idf.py -p /dev/tty.usbserial-0001 erase-flash` |
| Clean build dir | `idf.py fullclean` |
| Size summary | `idf.py size` / `idf.py size-components` / `idf.py size-files` |

### Monitor keys
- `Ctrl+]` — exit monitor
- `Ctrl+T` then `Ctrl+H` — help menu
- `Ctrl+T` then `Ctrl+R` — reset the board
- `Ctrl+T` then `Ctrl+F` — build + flash app, then continue monitoring
- `Ctrl+T` then `Ctrl+A` — build + flash app only

The monitor decodes crash backtraces (`Backtrace: 0x400d...`) into file:line automatically, using `build/<project>.elf`.

### If flashing fails to connect
`Failed to connect to ESP32: No serial data received` → hold the **BOOT** button, start flashing, release BOOT when `Connecting...` appears. If that is needed every time, a 10 µF cap between EN and GND fixes the auto-reset timing.

---

## 4. Creating a new project

### An app on the kit

Copy the example closest to what you need, for instance:

```bash
mkdir apps/my_app
cp -R examples/04_wifi/CMakeLists.txt examples/04_wifi/sdkconfig.defaults examples/04_wifi/main apps/my_app/
# change the name in project(...) in apps/my_app/CMakeLists.txt
./run.sh my_app
```

`main/CMakeLists.txt` lists the components the app uses. The app gets the board's settings and partition table through `tools/kit.cmake`, and Wi-Fi credentials from the board's storage.

### A plain ESP-IDF project

Without the kit's components, for trying one of ESP-IDF's own examples:

```bash
cd ~/esp32-netkit
idf.py create-project my_app          # empty skeleton
# or copy an example:
cp -r esp-idf/examples/wifi/getting_started/station ./wifi_station
cd wifi_station
idf.py set-target esp32
echo 'CONFIG_ESPTOOLPY_FLASHSIZE_4MB=y' >> sdkconfig.defaults
idf.py menuconfig                     # set SSID / password under "Example Configuration"
idf.py -p /dev/tty.usbserial-0001 flash monitor
```

Useful examples for this board:
- `esp-idf/examples/wifi/getting_started/station` — connect to an AP
- `esp-idf/examples/wifi/getting_started/softAP` — board as AP
- `esp-idf/examples/protocols/http_server/simple` — HTTP server
- MQTT is a registry component since v6.0: `idf.py add-dependency "espressif/mqtt"`
- `esp-idf/examples/protocols/sockets/` — raw TCP/UDP
- `esp-idf/examples/get-started/blink` — LED (DevKit V1 onboard LED = **GPIO2**)

Add a component from the registry: `idf.py add-dependency "espressif/led_strip^3"`.

---

## 5. "Device tree" in ESP-IDF = Kconfig / sdkconfig

ESP-IDF does **not** use a Linux/Zephyr-style device tree. Hardware and feature configuration is split as follows:

| What | Where |
|---|---|
| Chip target | `idf.py set-target esp32` |
| Build/SoC/driver/Wi-Fi/FreeRTOS options | `idf.py menuconfig` → saved to `sdkconfig` |
| Defaults you commit to git | `sdkconfig.defaults`, written by hand in kit apps (`idf.py save-defconfig` would also write the board's settings into it) |
| Your own config options | `main/Kconfig.projbuild` (shows up in menuconfig) |
| Pin assignment (GPIO, I2C, SPI, UART pins) | In C code via driver structs, e.g. `gpio_config_t`, `i2c_master_bus_config_t`, `spi_bus_config_t` — often exposed as Kconfig options |
| Flash layout | Partition table: menuconfig → *Partition Table*, or a custom `partitions.csv` |

Notes:
- `sdkconfig` is regenerated from `sdkconfig.defaults` if you delete it. Commit `sdkconfig.defaults`; committing `sdkconfig` is optional.
- In kit apps the folder of the board (`boards/<name>/`) sets the flash size and the partition table. Leave both out of the app's `sdkconfig.defaults`, or the app will not fit other boards.
- In a plain ESP-IDF project for this board, put `CONFIG_ESPTOOLPY_FLASHSIZE_4MB=y` in `sdkconfig.defaults`: the board has **4 MB** flash, and the IDF default is 2 MB.
- Custom partition table in a plain ESP-IDF project: set `CONFIG_PARTITION_TABLE_CUSTOM=y` and `CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions.csv"`, then `idf.py partition-table` to print it.

Minimal `partitions.csv` (4 MB, OTA-capable):
```
# Name,   Type, SubType, Offset,   Size
nvs,      data, nvs,     0x9000,   0x6000
otadata,  data, ota,     0xf000,   0x2000
phy_init, data, phy,     0x11000,  0x1000
ota_0,    app,  ota_0,   0x20000,  0x1E0000
ota_1,    app,  ota_1,   0x200000, 0x1E0000
```

### DevKit V1 pin notes
- Onboard LED: GPIO2. BOOT button: GPIO0. EN = reset.
- UART0 (console/flashing): GPIO1 TX, GPIO3 RX — do not reuse.
- GPIO6–11: connected to SPI flash — **never use**.
- GPIO34–39: input only, no pull-ups.
- Strapping pins (avoid driving at boot): GPIO0, 2, 5, 12, 15.
- ADC2 pins cannot be used while Wi-Fi is active — use ADC1 (GPIO32–39).
- Default I2C choice: SDA GPIO21, SCL GPIO22. VSPI: MOSI 23, MISO 19, SCK 18, CS 5.

---

## 6. Debugging

### a) Logging
```c
#include "esp_log.h"
static const char *TAG = "app";
ESP_LOGI(TAG, "value=%d", v);   // E, W, I, D, V levels
```
- Default log level: menuconfig → *Component config → Log*.
- Per-tag at runtime: `esp_log_level_set("wifi", ESP_LOG_WARN);`

### b) Crash analysis
- Panic backtrace is decoded automatically by `idf.py monitor`.
- Manual decode: `xtensa-esp32-elf-addr2line -pfiaC -e build/<project>.elf 0x400d1234 0x400d5678`
- Core dump to flash: menuconfig → *Component config → ESP System Settings → Core dump → Flash*, add a `coredump` partition (`coredump, data, coredump, , 64K`), then after a crash: `idf.py -p /dev/tty.usbserial-0001 coredump-info` (or `coredump-debug` for GDB).
- GDB stub over UART (no JTAG needed): menuconfig → *ESP System Settings → Panic handler behaviour → GDBStub on panic*. On crash, `idf.py monitor` drops into GDB.

### c) JTAG (breakpoints, stepping)
DevKit V1 has **no built-in JTAG**. Use an external probe (ESP-Prog or any FT2232H) wired as:

| ESP32 | JTAG |
|---|---|
| GPIO13 | TCK |
| GPIO12 | TDI |
| GPIO15 | TDO |
| GPIO14 | TMS |
| GND | GND |

Then, in two terminals from the project dir:
```bash
# terminal 1
openocd -f interface/ftdi/esp_ftdi.cfg -f target/esp32.cfg
#   (or: idf.py openocd --openocd-commands "-f interface/ftdi/esp_ftdi.cfg -f target/esp32.cfg")
# terminal 2
idf.py gdb          # or: idf.py gdbgui
```
Inside GDB: `mon reset halt`, `b app_main`, `c`, `bt`, `info threads`.
Note: GPIO12 is a strapping pin (flash voltage). If the board fails to boot with the probe attached, burn the flash-voltage eFuse (`python -m espefuse -p /dev/tty.usbserial-0001 set-flash-voltage 3.3V`). **That eFuse burn is irreversible.**

---

## 7. Low-level tools (esptool / espefuse)

The v6.0 releases of ESP-IDF use esptool v5: subcommands use hyphens (`flash-id`, not `flash_id`).

```bash
python -m esptool -p /dev/tty.usbserial-0001 chip-id
python -m esptool -p /dev/tty.usbserial-0001 flash-id        # chip type, MAC, flash size
python -m esptool -p /dev/tty.usbserial-0001 read-mac
python -m esptool -p /dev/tty.usbserial-0001 erase-flash
python -m esptool -p /dev/tty.usbserial-0001 read-flash 0 0x400000 backup.bin   # dump 4 MB
python -m esptool -p /dev/tty.usbserial-0001 write-flash 0x0 backup.bin         # restore dump
python -m esptool image-info build/<project>.bin

idf.py -p /dev/tty.usbserial-0001 efuse-summary              # read-only eFuse view
```

Flash a prebuilt image without `idf.py` (from `build/`):
```bash
python -m esptool --chip esp32 -p /dev/tty.usbserial-0001 -b 460800 \
  --before default-reset --after hard-reset write-flash "@flash_args"
```

> **Warning:** `espefuse burn-*` commands permanently modify the chip. Run `efuse-summary` and double-check before any burn.

---

## 8. Updating / switching ESP-IDF

The kit's version is the line `IDF_VERSION=...` in `setup.sh`, at present v6.0.3. `setup.sh` never changes an `esp-idf/` folder that holds another version: it stops and says which version the folder holds and which one the kit needs. You see that when your copy of the kit was set up while it still used v6.0, and when you change `IDF_VERSION` to try another version. In both cases:

```bash
cd ~/esp32-netkit
mv esp-idf esp-idf-old        # keep it until the new one works
./setup.sh
./run.sh <app> clean          # for each app, before its next build
```

`setup.sh` clones the new version (about 2 GB again) and runs its installer, which fetches the tools that have changed and updates ESP-IDF's Python environment in `~/.espressif/`. From v6.0 to v6.0.3 the compiler stays the same; GDB, OpenOCD and the ROM symbol files are newer.

Run `clean` because `run.sh` does not notice that ESP-IDF has changed. An app's `sdkconfig` and its build folders were written with the old version and would be used again, and the options that ESP-IDF offers differ between versions (from v6.0 to v6.0.3 those of mbedTLS, lwIP and Wi-Fi, among others). `clean` removes them, and the next build makes them again from the defaults. When everything works, delete `esp-idf-old/`.

To remove all installed tools: `rm -rf ~/.espressif` (other ESP-IDF projects use that folder too). `./setup.sh` installs them again.

---

## 9. Verified 01_hello output (this board)

```
I (185) app_init: ESP-IDF:          v6.0.3
Hello world!
This is esp32 chip with 2 CPU core(s), WiFi/BTBLE, silicon revision v3.1, 4MB external flash
Minimum free heap size: 304764 bytes
Restarting in 10 seconds...
```

---

## 10. On-device tests

`app_tests/` runs the Unity tests for every shared component on the board itself.

```bash
./run.sh app_tests test        # build, flash, wait for the result; exit code 0 = pass
```

The summary is at the end (N is the number of tests; Wi-Fi tests are ignored when the board has no credentials):
```
N Tests 0 Failures 0 Ignored
OK
APP_TESTS DONE: PASS
```
Add tests for a component in `app_tests/main/test_<component>.c` and list the file in `app_tests/main/CMakeLists.txt`.

### Integration tests

Tests that need a second machine live in `app_tests/integration/`. One command starts the test servers on this computer, flashes the board, tells it this computer's address and waits for the result:

```bash
./run.sh integration
```

How the tests are organised, the certificates and what has run on hardware: [docs/testing.md](docs/testing.md).

They cover DNS, TCP and UDP echo with the computer, a refused port, a connect timeout, a server that closes, and upload speed. The board needs Wi-Fi credentials (`./run.sh 04_wifi wifi-set`) and must be on the same network as the computer. The first time, macOS may ask whether Python may accept incoming connections.

They also cover HTTP, HTTPS, WebSocket (`ws://`, `wss://`) and TLS certificate checks against `tools/test_server.py`, and, with the roles swapped, the board's own HTTP/HTTPS/WebSocket server, which `tools/board_client.py` checks from the computer. For that last part the computer must be allowed to open connections to devices on the network: on macOS, System Settings > Privacy & Security > Local Network, allow the terminal program. A refusal shows as `No route to host`.

HTTP/2 and gRPC have 23 tests there as well (`test_net_http2_live.c`, `test_net_grpc_live.c`), against `tools/h2_server.py` and `tools/grpc_server.py`. `./run.sh integration` starts those two as programs of their own, because they need the Python environment `.tools/kit_env`.

`./run.sh integration stress` builds the same tests with the settings in `tools/sdkconfig.many_tls` and also runs the stress tests: three HTTPS and three WSS connections at the same time, all sending and receiving for 20 seconds. In the normal run these two are reported as ignored, because with the default settings six TLS connections leave too little memory for their traffic.

With `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y`, the line in `tools/sdkconfig.many_tls`, only the kit's `net_tls` may open TLS sessions. A build of any app with that option stops with `ERROR: TLS check failed ...` if other code does, for example Espressif's `esp_http_client`, and leaves no firmware. [docs/networking.md](docs/networking.md#the-build-check-for-dynamic-tls-buffers) says why and what to do then. `./run.sh integration tls-check` tests this check. It needs no board: it builds a combination that must be refused, into `app_tests/integration/build_tls_check/`, and exits with 0 if the build was stopped for that reason.

The test servers can also be run by hand, for trying things from the board or with `curl`:

```bash
. ./env.sh
python tools/test_server.py          # http/ws on 7781, https/wss on 7782, bad certificates on 7783-7785,
                                     # unusual TLS traffic on 7790-7796 (docs/testing.md has the list)
python tools/board_client.py BOARD_ADDRESS     # check a board running the integration firmware
./run.sh app_tests test-server       # the same test server through run.sh
./run.sh app_tests certs             # make the test certificates if they are missing
./run.sh 09_http2 h2-server          # HTTP/2: with TLS on 7786, without on 7787
./run.sh 10_grpc grpc-server         # gRPC: with TLS on 7788, without on 7789
curl --http2 --cacert certs/root_ca.pem https://localhost:7786/hello
```

### Internet tests

`app_tests/internet/` holds tests against public web sites. The board fetches `https://google.com/` and `https://www.google.com/` and prints each reply's status line and headers and the sizes, as this does on a computer:

```bash
curl -s -o /dev/null -D - -w "headers: %{size_header} bytes\nbody:    %{size_download} bytes\n" https://google.com
```

```bash
./run.sh internet
```

That flashes the board, stores the root certificate `app_tests/internet/root_ca.pem` on it (as `certs/root_ca.pem`, through the setup prompt) and waits for the result. The board accepts a site only if its certificate leads back to that root; the file in the repo is the one behind `google.com` (GTS Root R1). It replaces the root that was on the board; `./run.sh integration` puts the kit's test root back by itself.

For another site, get its root from this computer's list of trusted roots:

```bash
. ./env.sh
python tools/site_root.py example.org --out my_root.pem     # several host names give one file
./run.sh <app> put-file my_root.pem certs/root_ca.pem
```

### Hand-written or Espressif's HTTP and WebSocket

The calls in `net_http.h`, `net_ws.h` and `net_http_server.h` run on this repo's own code by default. Each can be switched to Espressif's implementation without changing the app:

| Calls | menuconfig entry | Line for the app's `sdkconfig.defaults` | Espressif code used |
|---|---|---|---|
| `http_get()`, `http_client_*()` | Kit: HTTP client | `CONFIG_NET_HTTP_IMPL_ESPRESSIF=y` | `esp_http_client` |
| `ws_connect()` and the calls on its connections | Kit: WebSocket client | `CONFIG_NET_WS_IMPL_ESPRESSIF=y` | `esp_transport_ws` |
| `http_server_start()`, `http_req_*()`, `http_reply*()` | Kit: HTTP server | `CONFIG_NET_HTTP_SERVER_IMPL_ESPRESSIF=y` | `esp_http_server`, `esp_https_server` |

```bash
./run.sh <app> menuconfig            # choose, then build as usual
./run.sh integration espressif       # the integration tests with all three on Espressif's code
```

After editing `sdkconfig.defaults`, run `./run.sh <app> clean` once. Espressif's code opens TLS connections through esp-tls, so these switches cannot be combined with `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y`: the build stops (see "Integration tests" above). What behaves differently is listed in the help text of each menu entry. The hand-written code is the one this repo maintains and tests fully: it is smaller (about 80 KB less flash with all three) and was faster in our measurements, which were made with ESP-IDF v6.0; the Espressif variants are there for comparison and have known failing tests (see `LATER.md`).

### Test certificates

```bash
. ./env.sh
python tools/make_certs.py           # creates certs/ if missing
python tools/make_certs.py --force   # new root as well; rebuild the test firmware afterwards
```

`certs/` (git-ignored) holds one root certificate, `root_ca.pem`, used by both sides: the board trusts it when it connects to the computer's test servers, and the computer trusts it when it connects to the board. Signed by it: `board.pem` for the board's server (name `esp32.test`) and `server.pem` for the computer's servers, plus deliberately bad ones (`wrong_host`, `expired`, `wrong_issuer`) that the board must refuse. The test projects build the root and the board's certificate into the firmware. These are test certificates; the private keys lie unprotected next to them.

To use TLS in your own app, the board needs the root certificate of the server it talks to as `certs/root_ca.pem` in storage (`storage_write(STORAGE_PATH_ROOT_CA, pem, strlen(pem))`), and the clock set (`net_time_sync(10000)`) after Wi-Fi connects.

To put a certificate on the board from the computer, use `put-file` (the app on the board must call `net_provision_serial`; close the monitor first):

```bash
./run.sh 06_https_get put-file certs/root_ca.pem certs/root_ca.pem     # the root the board trusts as a client
./run.sh 08_http_server put-file certs/board.pem certs/server.pem      # the board's own certificate, as a server
./run.sh 08_http_server put-file certs/board.key certs/server.key      # and its key
```

The first name is the file on the computer (looked for where the command is typed, then in the repo root), the second its name in the board's storage. Files up to 16 KB. The content is checked with a CRC-32 and written in one step; it is not echoed on the console.

### Video: `camera_streamer` without a camera

`apps/camera_streamer/` turns frames into a live `.mp4` stream (H.264 without compression, see `apps/camera_streamer/README.md`). The camera driver is not written yet, so the frames come from the board's own test pattern or from this computer:

```bash
./run.sh camera_streamer flash                 # needs Wi-Fi credentials on the board (wifi-set)
./run.sh camera_streamer set-source            # frames come from this computer (setting video.src)
./run.sh camera_streamer frame-server          # ffmpeg makes them: test picture, 160x120, 5 a second
ffplay -fflags nobuffer http://<board>:8080/stream.mp4

./run.sh camera_streamer frame-server --source clip.mp4     # or a video file, or --source camera
./run.sh camera_streamer set-source pattern    # back to the board's own test pattern
```

The whole path as one test, with this computer at both ends (it restarts the board, feeds it frames, records its stream, decodes it with ffmpeg and compares every picture with the frames handed out):

```bash
./run.sh camera_streamer video-check 20        # exit code 0 = every picture as sent
```

The video tests that need no computer are part of `app_tests` (`test_video.c`).

### Setup prompt on the board

Apps that use Wi-Fi offer a setup prompt for 3 seconds after reset. Press Enter in the monitor, then:

```
setup> wifi                     enter the Wi-Fi name and password
setup> set echo.host 192.168.x.x
setup> mac private              private | random | factory | aa:bb:cc:dd:ee:ff
setup> put NAME SIZE CRC        store a file; sent by ./run.sh <app> put-file LOCAL NAME
setup>                          (empty line) continue booting
```

`put` is meant for a program, not for typing: after the command the board asks for the content at `data> ` prompts, as lines of hex digits (two for each byte, at most 64 bytes in a line), and answers `saved NAME (SIZE bytes)` or `not saved: <why>`. `CRC` is the CRC-32 of the content in hex. `tools/board_setup.py --put LOCAL NAME` does all of it.

### Network examples

| Example | Shows | On the computer |
|---|---|---|
| `05_tcp_echo` | TCP and UDP with `net_socket` | `./run.sh 05_tcp_echo echo-server` |
| `06_https_get` | HTTP and HTTPS requests with `net_http` | `./run.sh 06_https_get test-server` |
| `07_websocket` | a WebSocket that stays open, text and binary, with `net_ws` | `./run.sh 07_websocket test-server` |
| `08_http_server` | the board as HTTP, HTTPS and WebSocket server with `net_http_server` | a browser or `curl` |
| `09_http2` | HTTP/2 requests with `net_http2` (section 12) | `./run.sh 09_http2 h2-server` |
| `10_grpc` | gRPC calls with `net_grpc` (section 12) | `./run.sh 10_grpc grpc-server` |
| `13_ws_h2` | three WebSockets on one TCP connection with `net_ws_h2` (section 12) | `./run.sh 13_ws_h2 h2-server` |

Each has a README with the commands and the output to expect. 05 to 07, 09, 10 and 13 need this computer's address on the board (`set-host`); 06 and 07 also need the test root certificate (`put-file certs/root_ca.pem certs/root_ca.pem`).

---

## 11. Flash layout and stored data

Partition table: `boards/devkit_v1/partitions.csv`.

| Offset | Size | Name | Holds |
|---|---|---|---|
| `0x1000` | 28 KB | bootloader | second-stage bootloader |
| `0x8000` | 4 KB | partition table | this table |
| `0x9000` | 24 KB | `nvs` | Wi-Fi driver internals (calibration, its own settings) |
| `0xF000` | 4 KB | `phy_init` | radio calibration defaults |
| `0x10000` | 2 MB | `factory` | the app |
| `0x210000` | 1.9 MB | `app_data` | LittleFS, mounted at `/data` |
| `0x3F0000` | 64 KB | `coredump` | reserved for crash dumps |

Inside `app_data` (through the `storage` component):

| Path | Content | Typical size |
|---|---|---|
| `kv/<key>` | one setting per file (`storage_kv_set/get`) | bytes |
| `kv/wifi.ssid`, `kv/wifi.pass` | Wi-Fi credentials | up to 32 and 63 bytes |
| `kv/wifi.mac`, `kv/wifi.mac.private` | MAC address mode, and the generated private address | under 20 bytes |
| `certs/root_ca.pem` | server root certificate | 1 to 2 KB |
| `certs/client.pem`, `certs/client.key` | client certificate and key (names reserved; nothing uses them yet) | 1 to 3 KB each |

Each file takes at least one 4 KB flash block, so a dozen small files use about 50 KB of the 1.9 MB.

The data is not encrypted: anyone holding the board can read it out.

Useful commands:
```bash
idf.py partition-table                       # print the table of the current project
./run.sh 03_storage erase-data               # wipe app_data only
python -m esptool -p /dev/tty.usbserial-0001 read-flash 0x210000 0x1E0000 app_data.bin   # back up app_data
```

---

## 12. Protobuf, HTTP/2 and gRPC

Examples: `11_protobuf` (messages only, no network), `09_http2`, `10_grpc`. Each has a README with the details; this is the overview.

### Protobuf in an app

Messages are described in a `.proto` file. nanopb's generator turns it into a C structure and a description that `pb_encode()` and `pb_decode()` use. An app says that it uses protobuf in the `CMakeLists.txt` of its `main/` folder:

```cmake
idf_component_register(SRCS "main.c"
                       PRIV_REQUIRES storage nanopb)     # 1. the library
kit_proto("sensor.proto")                                # 2. the app's .proto files
```

With those two things `./run.sh <app> build` runs the generator before compiling (the same as `python generator/nanopb_generator.py sensor.proto` by hand) and again whenever the `.proto` file changes. The result, `sensor.pb.h` and `sensor.pb.c`, is in `build/proto/main/` and is not kept in git. Apps without those two things do not run the generator and need neither nanopb nor `.tools/kit_env`.

A file `sensor.options` next to `sensor.proto` gives the largest size of each `string`, `bytes` and `repeated` field, which makes them plain arrays in the structure:

```
demo.Reading.sensor     max_size:16
demo.Reading.history    max_count:8
```

| Task | Command |
|---|---|
| Generate only, and say where the files are | `./run.sh <app> proto` |
| Generate from any `.proto` file, result next to it | `./run.sh <app> proto path/to/file.proto` |
| Show the content of encoded bytes (hex from the board) | `./run.sh <app> proto-decode FILE.proto package.Message HEX` |

nanopb is 8 KB of flash. Under "Kit: protobuf (nanopb)" in `menuconfig` the error texts and the 64-bit field types can be left out (6.7 KB with both, measured with ESP-IDF v6.0). `app_tests` has four tests for protobuf (`test_nanopb.c`); they need no computer.

### HTTP/2

`net_http2.h` has the same calls as `net_http.h` with the prefix `http2_`: `http2_get()`, `http2_post()`, and a client object (`http2_client_open/request/read/read_all/header/trailer/close`).

- `https://` is TLS, and the server must agree to HTTP/2 during the TLS handshake. Certificate and clock as for any TLS connection (section 10).
- `http://` is HTTP/2 without TLS from the first byte, for servers set up that way (the test server, gRPC servers in a private network).
- One request at a time on a connection. No server push, no request bodies sent in pieces.

### Several WebSockets on one connection

`net_ws_h2.h`: `ws_h2_open(url, timeout_ms)`, then `ws_h2_connect(h2, "/path", headers)` for each WebSocket. The result is used with the functions of `net_ws.h`. The server must support WebSockets over HTTP/2 (RFC 8441); `ws_connect()` is for all others. When it is worth it, and how to find out what a server can do: [docs/websocket-sharing.md](docs/websocket-sharing.md).

### gRPC

`net_grpc.h`: `grpc_open(url, timeout_ms)`, then `grpc_call(channel, "/package.Service/Method", RequestType_fields, &request, ReplyType_fields, &reply, &status)`, with the message types from the app's `.proto` file. One request message and one reply message per call; no streaming. A failed call gives a gRPC status code and text (`grpc_status_name()` turns the code into its name).

### Test servers on the computer

| Server | Start | Ports | Built on |
|---|---|---|---|
| HTTP/2 | `./run.sh 09_http2 h2-server` | 7786 TLS, 7787 no TLS | Python `h2` |
| gRPC | `./run.sh 10_grpc grpc-server` | 7788 TLS, 7789 no TLS | Google's gRPC for Python |

Both use the test certificates in `certs/` and need `.tools/kit_env`. What they answer is listed at the top of `tools/h2_server.py` and `tools/grpc_server.py`. The gRPC server reads the `.proto` files of the example and of the tests when it starts.

### What it costs

Flash, measured in the builds of the examples (19 December 2026, ESP-IDF v6.0.3):

| Part | Flash |
|---|---|
| nghttp2, the HTTP/2 library | 62.7 KB |
| `net_http2` | 4.1 KB |
| nanopb | 8.0 KB |
| `net_grpc` | 1.9 KB |
| `09_http2`, whole app | 974 KB |
| `10_grpc`, whole app | 983 KB |
| `11_protobuf`, whole app (no Wi-Fi) | 186 KB |

RAM: an open HTTP/2 connection takes 27 to 28 KB of heap, 16 KB of it a send buffer inside nghttp2, and 48 to 51 KB with TLS (measured on the board). More figures are in [docs/measurements.md](docs/measurements.md).

