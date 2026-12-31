#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
#
# Build, flash, inspect and debug an app.
#
#   ./run.sh list
#   ./run.sh <app> [command] [args]
#
# <app> is a folder name under examples/ or apps/ (e.g. 02_tasks), "app_tests", or a path.
# Run "./run.sh help" for the commands.
# Serial port: found automatically, or set ESPPORT=/dev/...
# One command at a time uses the board; others wait up to BOARD_WAIT seconds (1800).
# Board: devkit_v1, or set BOARD=<folder under boards/>  (docs/boards.md)

set -eu

ROOT="$(cd "$(dirname "$0")" && pwd)"

fail() { printf 'ERROR: %s\n' "$*" >&2; exit 1; }

usage() {
    cat <<'USAGE'
Usage: ./run.sh list
       ./run.sh <app> [command] [args]
       BOARD=<name> ./run.sh <app> [command] [args]
                    for another board: a folder under boards/ (default: devkit_v1)
       BOARD_WAIT=<seconds> ./run.sh <app> [command] [args]
                    how long to wait while another run.sh command, from this or
                    another copy of the repo, uses the board (default: 1800)

Everyday
  run          build, flash, open the monitor (default)
  build        build only
  flash        build and flash
  monitor      open the serial monitor              (Ctrl+] exits)
  test         build, flash, wait for the app_tests result; exit code 0 = pass
  ./run.sh integration
               tests that need this computer as the other end (TCP, UDP, DNS, HTTP,
               HTTPS, WebSocket, and the board as server): makes the test certificates,
               starts test servers here, flashes app_tests/integration, exits 0 on pass
  ./run.sh integration stress
               the same and the stress tests (3 HTTPS and 3 WSS connections at once),
               built with the settings for many TLS connections (tools/sdkconfig.many_tls)
  ./run.sh integration espressif
               the same, with Espressif's HTTP client behind the kit's calls
  ./run.sh integration tls-check
               no board needed: builds a combination that must be refused (the
               settings for many TLS connections with Espressif's HTTP and
               WebSocket code, which opens TLS connections of its own) and exits 0 if the build
               was stopped for that reason (tools/kit_tls_check.cmake)
  ./run.sh internet
               tests against public web sites: HTTPS GET to google.com, printing the
               reply headers and the sizes of headers and body. Stores the root
               certificate app_tests/internet/root_ca.pem on the board first
               (for another site: tools/site_root.py HOST --out that file)

Board settings (the app must call net_provision_serial)
  set KEY VALUE    store a setting on the board
  set-host         store this computer's address on the board (settings echo.host
               and test.host), for the examples that talk to this computer
  put-file LOCAL NAME
               store the file LOCAL on the board as NAME (up to 16 KB), e.g.
               put-file certs/root_ca.pem certs/root_ca.pem
  echo-server      run the TCP/UDP echo server on this computer (port 7777)
  frame-server [--source S] [--size WxH] [--fps N]
               make video frames on this computer with ffmpeg and hand them to
               camera_streamer (port 8090; see tools/frame_server.py)
  set-source [SRC] store where camera_streamer gets its frames (setting video.src):
               this computer's frame server (default), "pattern", "camera",
               "camera-mjpeg" (the camera's own JPEGs at /stream.mjpeg) or
               "camera-raw" (its pictures not compressed at /stream.yuv)
  video-check [SECONDS] [frame-server options]
               the video path with this computer at both ends: restarts the board
               (camera_streamer must be flashed), feeds it frames, records its
               stream and compares every picture with the frames handed out;
               exit code 0 = the same (video.codec plain), or close to them
               (video.codec h264, which compresses)
  test-server      run the HTTP/HTTPS/WebSocket test server on this computer
               (ports 7781 to 7785 and 7790 to 7795; see tools/test_server.py)
  h2-server        run the HTTP/2 test server on this computer
               (port 7786 with TLS, 7787 without; see tools/h2_server.py)
  grpc-server      run the gRPC test server on this computer
               (port 7788 with TLS, 7789 without; see tools/grpc_server.py)
  certs            make the test certificates in certs/ if they are missing
  wifi-set [FILE]  flash, then store the Wi-Fi name and password from FILE on the
               board (default: wifi-cred.txt in the repo root, git-ignored).
               Stored on the board, so every app can use them afterwards.

Protobuf (for apps that name .proto files with kit_proto() in main/CMakeLists.txt;
a normal build turns them into C by itself. See examples/11_protobuf)
  proto        make the .pb.c and .pb.h files of the app without compiling it,
               and say where they are
  proto FILE.proto...
               run nanopb's generator on any .proto file: FILE.pb.c and FILE.pb.h
               are written next to it
  proto-decode FILE.proto MESSAGE HEX
               show what encoded bytes contain, e.g. the hex a board printed

Size
  size         binary size: totals, flash and RAM use, room left in the app partition
  size-detail  the same per component and per source file
               (more build-time analysis: ./analyze.sh help)

Debug
  debug        debug build (GDB over serial, -Og, stack and heap checks),
               flash, open the monitor. In the monitor:
                 Ctrl+C   stop the program and open GDB
                 a crash  opens GDB at the faulting line
  gdb          stop a board that runs a debug build and attach GDB to it. The
               board stays stopped afterwards: reset it to run again
  decode ADDR...   turn crash addresses (0x400d....) into function, file:line
  tasks-help   GDB commands worth knowing

Housekeeping
  menuconfig   edit the configuration
  clean        delete build output (of all boards)
  erase-data   erase only the stored files and settings (asks first)
  erase        erase the whole flash chip (asks first)
USAGE
}

gdb_help() {
    cat <<'GDBHELP'
GDB quick reference (after Ctrl+C in "./run.sh <app> debug")
  bt                   call stack of the current task
  info threads         all FreeRTOS tasks
  thread 3             switch to task 3, then bt
  frame 2              select a stack frame
  info locals          local variables in that frame
  p var   p/x var      print a variable (hex)
  p *ptr@8             print 8 items from a pointer
  x/16xb addr          dump 16 bytes of memory
  b file.c:42          breakpoint (the ESP32 has 2 hardware breakpoints)
  watch var            stop when var changes (2 watchpoints)
  c  n  s  finish      continue, next line, step into, run to return
  q                    quit GDB; the monitor resumes
Breakpoints only work on code in flash through hardware breakpoints, so
keep at most 2 set at a time.
GDBHELP
}

[ $# -ge 1 ] || { usage; exit 1; }

case "$1" in
    help|-h|--help) usage; exit 0 ;;
    list)
        for d in "$ROOT"/examples/*/ "$ROOT"/apps/*/ "$ROOT"/app_tests/ "$ROOT"/app_tests/integration/ "$ROOT"/app_tests/internet/; do
            [ -f "$d/CMakeLists.txt" ] && echo "${d#"$ROOT"/}" | sed -e 's|^examples/||' -e 's|^apps/||' -e 's|/$||'
        done
        exit 0 ;;
esac

# "./run.sh integration" = the integration tests, with the test servers on this computer.
if [ "$1" = "integration" ] && [ $# -eq 1 ]; then
    set -- app_tests/integration integration
elif [ "$1" = "integration" ] && [ $# -eq 2 ]; then
    set -- app_tests/integration integration "$2"
elif [ "$1" = "internet" ] && [ $# -eq 1 ]; then
    # "./run.sh internet" = the tests against public web sites.
    set -- app_tests/internet internet
elif [ "$1" = "integration" ]; then
    fail "Use: ./run.sh integration [stress|espressif|tls-check]. To build the tests only: ./run.sh app_tests/integration build"
elif [ "$1" = "internet" ]; then
    fail "Use: ./run.sh internet. To build the tests only: ./run.sh app_tests/internet build"
fi

APP="$1"
CMD="${2:-run}"
shift
[ $# -gt 0 ] && shift
START_DIR="$(pwd)"

BOARD="${BOARD:-devkit_v1}"
[ -f "$ROOT/boards/$BOARD/sdkconfig.defaults" ] || fail "No board named '$BOARD'. Boards: $(ls "$ROOT/boards" | tr '\n' ' ')(see docs/boards.md)"

if   [ -f "$ROOT/examples/$APP/CMakeLists.txt" ]; then APP_DIR="$ROOT/examples/$APP"
elif [ -f "$ROOT/apps/$APP/CMakeLists.txt" ];     then APP_DIR="$ROOT/apps/$APP"
elif [ -f "$ROOT/$APP/CMakeLists.txt" ];          then APP_DIR="$ROOT/$APP"
elif [ -f "$APP/CMakeLists.txt" ];                then APP_DIR="$(cd "$APP" && pwd)"
else fail "No app named '$APP'. Try: ./run.sh list"
fi

if [ "$CMD" = "tasks-help" ]; then gdb_help; exit 0; fi

if ! command -v idf.py >/dev/null 2>&1; then
    [ -f "$ROOT/esp-idf/export.sh" ] || fail "ESP-IDF is not installed. Run ./setup.sh first."
    set +eu
    # shellcheck disable=SC1091
    . "$ROOT/env.sh" >/dev/null 2>&1 || fail "Could not activate ESP-IDF. Run: . ./env.sh"
    set -eu
fi

find_port() {
    if [ -n "${ESPPORT:-}" ]; then echo "$ESPPORT"; return 0; fi
    found=""
    count=0
    for p in /dev/tty.usbserial-* /dev/tty.SLAB_USBtoUART* /dev/tty.wchusbserial* \
             /dev/tty.usbmodem* /dev/ttyUSB* /dev/ttyACM*; do
        [ -e "$p" ] || continue
        found="$found $p"
        count=$((count + 1))
    done
    [ "$count" -ge 1 ] || fail "No serial port found. Plug in the board, or set ESPPORT=/dev/... (To build without a board: ./run.sh $APP build)"
    [ "$count" -eq 1 ] || fail "Several serial ports found:$found
Choose one: ESPPORT=/dev/... ./run.sh $APP $CMD"
    echo "${found# }"
}

# Stop early, with the culprit named, when another program has the port open.
check_port_free() {
    holder="$(lsof "$1" 2>/dev/null | awk 'NR==2 {print $1 " (pid " $2 ")"}')"
    [ -z "$holder" ] || fail "$1 is in use by $holder. Close it and try again."
}

# Take the board on PORT for the rest of this command, waiting for other run.sh
# commands that use it. The lock is a file outside the repo, so it also holds
# between git worktrees and copies of the repo. It is released when this script
# and what it started have ended (tools/board_lock.py). Build before taking it,
# so that others can use the board during the build.
take_board() {
    case "${BOARD_WAIT:-1800}" in
        *[!0-9]*) fail "BOARD_WAIT must be a whole number of seconds, not '$BOARD_WAIT'" ;;
    esac
    case "$CMD" in
        run|monitor|debug|gdb) ends=stays ;;
        *)                     ends=ends ;;
    esac
    # /dev/tty.X and /dev/cu.X are the same board.
    name="$(basename "$PORT" | sed -e 's/^tty\.//' -e 's/^cu\.//')"
    lock="/tmp/esp32-netkit-$(id -u)-$name.lock"
    exec 9>>"$lock" || fail "Cannot open the lock file $lock"
    python "$ROOT/tools/board_lock.py" 9 "$lock" "${BOARD_WAIT:-1800}" "$ends" \
        "\"run.sh $APP $CMD\" (pid $$, in $ROOT)" || exit 1
    check_port_free "$PORT"
}

# Where a build goes, and the idf.py arguments for it. The default board builds
# in build/ with the app's sdkconfig. Every other board, and the variants
# "debug" and "espressif", have a folder with an sdkconfig of their own.
#   use_build VARIANT [more idf.py arguments]
use_build() {
    OUT=build
    [ "$BOARD" = "devkit_v1" ] || OUT="${OUT}_$BOARD"
    [ -z "$1" ] || OUT="${OUT}_$1"
    shift
    BUILD_ARGS=(-B "$OUT" -D "BOARD=$BOARD")
    [ "$OUT" = "build" ] || BUILD_ARGS+=(-D "SDKCONFIG=$OUT/sdkconfig")
    [ $# -eq 0 ] || BUILD_ARGS+=("$@")
}
idf() { idf.py "${BUILD_ARGS[@]}" "$@"; }

# Name of a compiler tool for the chip of the current build, e.g. xtensa-esp32-elf-gdb.
chip_tool() {
    prefix="$(grep -o 'CONFIG_SDK_TOOLPREFIX="[^"]*"' "$OUT/config/sdkconfig.h" 2>/dev/null | cut -d'"' -f2 || true)"
    echo "${prefix:-xtensa-esp32-elf-}$1"
}

# Newest app ELF: prefer the normal build unless only a debug build exists.
find_elf() {
    for dir in "$@"; do
        for f in "$APP_DIR/$dir"/*.elf; do
            [ -f "$f" ] && { echo "$f"; return 0; }
        done
    done
    return 1
}

# The kit's own Python environment (made by setup.sh): nanopb's generator,
# the HTTP/2 and gRPC test servers. See tools/kit_env.py.
KIT_PY="$ROOT/.tools/kit_env/bin/python"
need_kit_env() {
    [ -x "$KIT_PY" ] || fail "The Python environment .tools/kit_env is missing. Run ./setup.sh to make it."
}

# A file named on the command line: in the app's folder, or where the command was typed.
find_file() {
    if   [ -f "$1" ];            then echo "$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
    elif [ -f "$START_DIR/$1" ]; then echo "$(cd "$(dirname "$START_DIR/$1")" && pwd)/$(basename "$1")"
    else fail "No such file: $1"
    fi
}

cd "$APP_DIR"
use_build ""

case "$CMD" in
    build)      idf build
                echo "To put it on the board: $([ "$BOARD" = devkit_v1 ] || echo "BOARD=$BOARD ")./run.sh $APP flash" ;;
    flash)      PORT="$(find_port)"; idf build; take_board; idf -p "$PORT" flash ;;
    monitor)    PORT="$(find_port)"; take_board; idf -p "$PORT" monitor ;;
    run)        PORT="$(find_port)"; idf build; take_board; idf -p "$PORT" flash monitor ;;
    menuconfig) idf menuconfig ;;
    clean)      rm -rf build build_* sdkconfig sdkconfig.old
                echo "Removed build output and sdkconfig in $APP_DIR (settings are rebuilt from the defaults)" ;;

    integration)
        # "espressif": the same tests with Espressif's implementations behind the
        # kit's calls (tools/sdkconfig.espressif), built into build_espressif/.
        # "stress": with the settings for many TLS connections
        # (tools/sdkconfig.many_tls), which the stress tests need, and with a
        # heap that notices writes past a block (tools/sdkconfig.heap_check).
        case "${1:-}" in
            '') ;;
            espressif) use_build espressif -D KIT_ESPRESSIF=1 ;;
            stress)    use_build stress -D KIT_MANY_TLS=1 -D KIT_HEAP_CHECK=1 ;;
            tls-check)
                # A test of the build, without the board. With the settings for
                # many TLS connections only net_tls may open TLS sessions, and
                # a build in which other code does must stop
                # (tools/kit_tls_check.cmake). Here Espressif's implementations
                # are that other code. The test passes when the build is
                # stopped by that check and leaves no firmware.
                use_build tls_check -D KIT_MANY_TLS=1 -D KIT_ESPRESSIF=1
                mkdir -p "$OUT"
                LOG="$OUT/tls_check.log"
                echo "Building a combination that must be refused (output in $APP_DIR/$LOG) ..."
                if idf build >"$LOG" 2>&1; then
                    fail "TLS CHECK TEST FAILED: the build went through. It has CONFIG_MBEDTLS_DYNAMIC_BUFFER=y and Espressif's esp-tls, and must be stopped."
                fi
                # The check's message must be there, and name Espressif's TLS.
                grep -q '^ERROR: TLS check failed' "$LOG" && grep 'libesp-tls\.a(' "$LOG" ||
                    fail "TLS CHECK TEST FAILED: the build failed, but not because of the TLS check. See $APP_DIR/$LOG"
                for f in "$OUT"/*.elf "$OUT"/*.bin; do
                    [ ! -e "$f" ] || fail "TLS CHECK TEST FAILED: the build was stopped, but left $APP_DIR/$f"
                done
                echo "TLS CHECK TEST PASSED: the build was stopped, and no firmware is left"
                exit 0 ;;
            *) fail "Unknown variant '$1'. Use: ./run.sh integration [stress|espressif|tls-check]" ;;
        esac
        PORT="$(find_port)"
        idf build
        take_board
        idf -p "$PORT" flash
        python "$ROOT/tools/integration.py" "$PORT"
        ;;

    internet)
        # Tests against public web sites. The root certificate in the app's
        # folder is stored on the board first.
        PORT="$(find_port)"
        idf build
        take_board
        idf -p "$PORT" flash
        python "$ROOT/tools/internet.py" "$PORT" --root "$APP_DIR/root_ca.pem"
        ;;

    test)
        PORT="$(find_port)"
        idf build
        take_board
        idf -p "$PORT" flash
        python "$ROOT/tools/wait_tests.py" "$PORT" "${1:-300}"
        ;;

    size|size-detail)
        exec "$ROOT/analyze.sh" "$APP_DIR" "$CMD"
        ;;

    debug)
        use_build debug -D KIT_DEBUG=1
        PORT="$(find_port)"
        idf build
        if ! grep -q '^CONFIG_ESP_SYSTEM_GDBSTUB_RUNTIME=y' "$OUT/sdkconfig"; then
            fail "GDB support is not in this build. Add 'diag' (or 'esp_gdbstub') to PRIV_REQUIRES in $APP_DIR/main/CMakeLists.txt, then run: ./run.sh $APP clean"
        fi
        take_board
        echo "In the monitor: Ctrl+C opens GDB, Ctrl+] exits. GDB commands: ./run.sh $APP tasks-help"
        idf -p "$PORT" flash monitor
        ;;
    gdb)
        use_build debug -D KIT_DEBUG=1
        ELF="$(find_elf "$OUT")" || fail "No debug build. Run first: ./run.sh $APP debug"
        PORT="$(find_port)"
        take_board
        # Ctrl+C (0x03) on the serial line makes the running program enter its GDB stub.
        python -c "
import serial, sys, time
s = serial.Serial()
s.port, s.baudrate, s.dtr, s.rts = sys.argv[1], 115200, False, False
s.open(); s.write(b'\x03'); s.flush(); time.sleep(0.3); s.close()" "$PORT"
        # On macOS GDB needs the "cu." name of the port. Opening the "tty." name
        # waits for a modem signal that these boards never give: GDB hangs, and
        # the port stays busy until the board is plugged in again.
        GDB_PORT="$PORT"
        case "$PORT" in
            /dev/tty.*) [ ! -e "/dev/cu.${PORT#/dev/tty.}" ] || GDB_PORT="/dev/cu.${PORT#/dev/tty.}" ;;
        esac
        "$(chip_tool gdb)" -ex "set serial baud 115200" -ex "target remote $GDB_PORT" "$ELF"
        ;;
    decode)
        [ $# -ge 1 ] || fail "Give the addresses from the crash, e.g.: ./run.sh $APP decode 0x400d1234 0x400d5678"
        ELF="$(find_elf "$OUT" "${OUT}_debug")" || fail "No build found. Run: ./run.sh $APP build"
        echo "Using $ELF"
        "$(chip_tool addr2line)" -pfiaC -e "$ELF" "$@"
        ;;

    erase)
        PORT="$(find_port)"
        printf 'Erase ALL flash on %s (app, settings, stored files)? [y/N] ' "$PORT"
        read -r answer
        [ "$answer" = "y" ] || [ "$answer" = "Y" ] || { echo "Cancelled."; exit 0; }
        take_board
        idf -p "$PORT" erase-flash
        ;;

    wifi-set)
        FILE="${1:-$ROOT/wifi-cred.txt}"
        [ -f "$FILE" ] || fail "No credentials file at $FILE. Create it with two lines:
  WIFI SSID: <network name>
  WIFI password: <password>"
        PORT="$(find_port)"
        idf build
        take_board
        idf -p "$PORT" flash
        python "$ROOT/tools/board_setup.py" "$PORT" --wifi "$FILE" \
            --wait "WIFI CONNECTED" --wait "WIFI NOT CONNECTED"
        ;;
    set)
        [ $# -ge 2 ] || fail "Usage: ./run.sh $APP set KEY VALUE"
        KEY="$1"; shift
        PORT="$(find_port)"
        take_board
        python "$ROOT/tools/board_setup.py" "$PORT" --set "$KEY=$*"
        ;;
    set-host)
        # Tell the board this computer's address: echo.host for 05_tcp_echo,
        # test.host for the examples that use tools/test_server.py.
        PORT="$(find_port)"
        take_board
        HOST_IP="$(python -c "import sys; sys.path.insert(0, '$ROOT/tools'); import echo_server; print(echo_server.local_ip())")"
        echo "This computer is $HOST_IP"
        python "$ROOT/tools/board_setup.py" "$PORT" --set "echo.host=$HOST_IP" --set "test.host=$HOST_IP"
        ;;
    put-file)
        [ $# -eq 2 ] || fail "Usage: ./run.sh $APP put-file LOCAL NAME   (e.g. put-file certs/root_ca.pem certs/root_ca.pem)"
        # LOCAL is looked for where the command was typed, then in the repo root.
        case "$1" in
            /*) LOCAL="$1" ;;
            *)  LOCAL="$START_DIR/$1"; [ -f "$LOCAL" ] || LOCAL="$ROOT/$1" ;;
        esac
        [ -f "$LOCAL" ] || fail "No file at $1"
        PORT="$(find_port)"
        take_board
        python "$ROOT/tools/board_setup.py" "$PORT" --put "$LOCAL" "$2"
        ;;
    echo-server)
        python "$ROOT/tools/echo_server.py" "$@"
        ;;
    frame-server)
        # Video frames for camera_streamer, made here with ffmpeg.
        python "$ROOT/tools/frame_server.py" "$@"
        ;;
    set-source)
        # Tell the board where its video frames come from (setting video.src):
        # this computer's frame server by default, or "pattern", "camera",
        # "camera-mjpeg", "camera-raw", or a URL.
        PORT="$(find_port)"
        take_board
        SRC="${1:-}"
        if [ -z "$SRC" ]; then
            HOST_IP="$(python -c "import sys; sys.path.insert(0, '$ROOT/tools'); import echo_server; print(echo_server.local_ip())")"
            SRC="http://$HOST_IP:8090"
        fi
        echo "Frames come from: $SRC"
        python "$ROOT/tools/board_setup.py" "$PORT" --set "video.src=$SRC"
        ;;
    video-check)
        # The whole video path with this computer at both ends: frames go to the
        # board, the board's stream comes back and is compared with them.
        RECORD_S=20
        case "${1:-}" in
            ''|*[!0-9]*) ;;
            *) RECORD_S="$1"; shift ;;
        esac
        PORT="$(find_port)"
        take_board
        python "$ROOT/tools/frame_server.py" --check "$RECORD_S" --serial "$PORT" "$@"
        ;;
    test-server)
        python "$ROOT/tools/test_server.py" "$@"
        ;;
    certs)
        python "$ROOT/tools/make_certs.py" "$@"
        ;;
    h2-server|grpc-server)
        need_kit_env
        # The server's certificate must be for this computer's current address:
        # make a new one if the address has changed (or there is none yet).
        HOST_IP="$(python -c "import sys; sys.path.insert(0, '$ROOT/tools'); import echo_server; print(echo_server.local_ip())")"
        python "$ROOT/tools/make_certs.py" --host "$HOST_IP" --if-needed --quiet
        if [ "$CMD" = "h2-server" ]; then SERVER=h2_server.py; else SERVER=grpc_server.py; fi
        "$KIT_PY" "$ROOT/tools/$SERVER" "$@"
        ;;

    proto)
        need_kit_env
        GENERATOR="$ROOT/third_party/nanopb/generator/nanopb_generator.py"
        [ -f "$GENERATOR" ] || fail "third_party/nanopb is missing. Run ./setup.sh to fetch it."
        if [ $# -eq 0 ]; then
            # The app's own files, through the build: only the generator step.
            grep -qs 'kit_proto(' main/CMakeLists.txt components/*/CMakeLists.txt ||
                fail "This app names no .proto files. In main/CMakeLists.txt, add nanopb to PRIV_REQUIRES
and, after idf_component_register(...), the line:  kit_proto(\"name.proto\")
See examples/11_protobuf."
            idf proto
            echo "Generated files:"
            ls "$OUT"/proto/*/*.pb.h "$OUT"/proto/*/*.pb.c | sed "s|^|  $APP_DIR/|"
        else
            # Any file, by hand: the result lands next to it.
            for f in "$@"; do
                PROTO="$(find_file "$f")"
                ( cd "$(dirname "$PROTO")" && "$KIT_PY" "$GENERATOR" "$(basename "$PROTO")" )
            done
        fi
        ;;
    proto-decode)
        need_kit_env
        [ $# -ge 3 ] || fail "Usage: ./run.sh $APP proto-decode FILE.proto MESSAGE HEX
for example:  ./run.sh 11_protobuf proto-decode main/sensor.proto demo.Reading 080112076b69746368656e"
        PROTO="$(find_file "$1")"; shift
        "$KIT_PY" "$ROOT/tools/proto_decode.py" "$PROTO" "$@"
        ;;

    erase-data)
        PORT="$(find_port)"
        [ -f "$OUT"/partition_table/partition-table.bin ] || fail "Build first: ./run.sh $APP build"
        printf 'Erase the stored files and settings (app_data partition) on %s? [y/N] ' "$PORT"
        read -r answer
        [ "$answer" = "y" ] || [ "$answer" = "Y" ] || { echo "Cancelled."; exit 0; }
        take_board
        python "$IDF_PATH/components/partition_table/parttool.py" -p "$PORT" \
            --partition-table-file "$OUT"/partition_table/partition-table.bin \
            erase_partition --partition-name app_data
        ;;

    *) usage; fail "Unknown command '$CMD'" ;;
esac
