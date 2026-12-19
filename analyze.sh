#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
#
# Build-time analysis: what is in the binary, how big, and what the compiler produced.
# Nothing here touches the board.
#
#   ./analyze.sh <app> <command> [args]
#
# <app> as in run.sh (02_tasks, app_tests, or a path). Run "./analyze.sh help".
# Uses the normal build (build/). For the debug build: BUILD=build_debug ./analyze.sh ...
# For another board: BOARD=<folder under boards/> ./analyze.sh ...  (docs/boards.md)

set -eu

ROOT="$(cd "$(dirname "$0")" && pwd)"
BOARD="${BOARD:-devkit_v1}"
# Same build folders as run.sh: build/ for the default board, build_<board>/ for others.
NORMAL_BUILD=build
[ "$BOARD" = "devkit_v1" ] || NORMAL_BUILD="build_$BOARD"
BUILD="${BUILD:-$NORMAL_BUILD}"

fail() { printf 'ERROR: %s\n' "$*" >&2; exit 1; }

usage() {
    cat <<'USAGE'
Usage: ./analyze.sh <app> <command> [args]

Size
  size               totals: flash and RAM per memory region, room left in the app partition
  size-detail        size per component and per source file
  symbols [N] [PATTERN]
                     the N largest functions and variables (default 30),
                     optionally only names or files matching PATTERN
  sections           every section of the ELF with address and size
  size-save [NAME]   remember the current build's size (default name: base)
  size-diff [NAME]   what grew or shrank since size-save

Code
  asm FUNCTION       disassembly of one function, with the C source interleaved
  asm-file FILE.c    disassembly of a whole source file, from its object file
  where SYMBOL       address, size, section and source line of a function or variable
  stack [N]          the N functions with the largest stack frames (default 25)
  calls FUNCTION     functions that FUNCTION calls directly
  strings [PATTERN]  text constants stored in the binary

Build
  config [PATTERN]   active configuration options, optionally filtered
  flags FILE.c       the exact compiler command used for a source file
  components         components linked into this app

Set BUILD=build_debug to inspect the debug build, BOARD=<name> for another board.
USAGE
}

[ $# -ge 1 ] || { usage; exit 1; }
case "$1" in help|-h|--help) usage; exit 0 ;; esac
[ $# -ge 2 ] || { usage; exit 1; }

APP="$1"; CMD="$2"; shift 2

case "$CMD" in
    size|size-detail|symbols|sections|size-save|size-diff|asm|asm-file|where|stack|calls|strings|config|flags|components) ;;
    *) usage >&2; fail "Unknown command '$CMD'" ;;
esac

if   [ -f "$ROOT/examples/$APP/CMakeLists.txt" ]; then APP_DIR="$ROOT/examples/$APP"
elif [ -f "$ROOT/apps/$APP/CMakeLists.txt" ];     then APP_DIR="$ROOT/apps/$APP"
elif [ -f "$ROOT/$APP/CMakeLists.txt" ];          then APP_DIR="$ROOT/$APP"
elif [ -f "$APP/CMakeLists.txt" ];                then APP_DIR="$(cd "$APP" && pwd)"
else fail "No app named '$APP'. Try: ./run.sh list"
fi

if ! command -v idf.py >/dev/null 2>&1; then
    [ -f "$ROOT/esp-idf/export.sh" ] || fail "ESP-IDF is not installed. Run ./setup.sh first."
    set +eu
    # shellcheck disable=SC1091
    . "$ROOT/env.sh" >/dev/null 2>&1 || fail "Could not activate ESP-IDF. Run: . ./env.sh"
    set -eu
fi

cd "$APP_DIR"

# Build first so the analysis always matches the current source.
if [ "$BUILD" = "$NORMAL_BUILD" ]; then
    [ -f "$ROOT/boards/$BOARD/sdkconfig.defaults" ] || fail "No board named '$BOARD'. See docs/boards.md"
    BUILD_ARGS=(-B "$BUILD" -D "BOARD=$BOARD")
    [ "$BUILD" = "build" ] || BUILD_ARGS+=(-D "SDKCONFIG=$BUILD/sdkconfig")
    BUILD_OUT="$(idf.py "${BUILD_ARGS[@]}" build 2>&1)" || { printf '%s\n' "$BUILD_OUT" | tail -30; fail "Build failed."; }
else
    [ -d "$BUILD" ] || fail "No $BUILD/ here. Create it first (for build_debug: ./run.sh $APP debug)."
    BUILD_OUT=""
fi

ELF=""
for f in "$BUILD"/*.elf; do [ -f "$f" ] && ELF="$f" && break; done
[ -n "$ELF" ] || fail "No ELF file in $APP_DIR/$BUILD"
MAP="${ELF%.elf}.map"

PREFIX="$(grep -o 'CONFIG_SDK_TOOLPREFIX="[^"]*"' "$BUILD/config/sdkconfig.h" 2>/dev/null | cut -d'"' -f2 || true)"
[ -n "$PREFIX" ] || PREFIX="xtensa-esp32-elf-"
NM="${PREFIX}nm"; OBJDUMP="${PREFIX}objdump"; READELF="${PREFIX}readelf"

SNAP_DIR="$APP_DIR/.size_snapshots"

# Passes text on, or only the lines that match the pattern, if one is given.
filter() {
    [ $# -ge 1 ] || { cat; return; }
    grep -i -- "$1" || fail "Nothing matches '$1'."
}

# Object file built from a given source file name.
find_obj() {
    matches="$(find "$BUILD" -name "$(basename "$1").obj" -not -path '*/bootloader/*' 2>/dev/null)"
    [ -n "$matches" ] || fail "No object file for '$1' in this build. Is the file part of the app?"
    if [ "$(printf '%s\n' "$matches" | wc -l)" -gt 1 ]; then
        # Several files share the name: narrow down with the path given.
        narrowed="$(printf '%s\n' "$matches" | grep -F "$1.obj" || true)"
        [ "$(printf '%s\n' "$narrowed" | grep -c .)" -eq 1 ] || fail "Several files are named '$1'; give more of the path:
$matches"
        matches="$narrowed"
    fi
    echo "$matches"
}

case "$CMD" in
    size)
        printf '%s\n' "$BUILD_OUT" | grep "binary size" || true
        idf.py -B "$BUILD" size 2>/dev/null | sed -n '/Memory Type Usage Summary/,/^Total image size/p'
        ;;
    size-detail)
        idf.py -B "$BUILD" size-components 2>/dev/null | sed -n '/Per-archive/,$p'
        idf.py -B "$BUILD" size-files 2>/dev/null | sed -n '/Per-file/,$p'
        ;;

    symbols)
        N=30; PATTERN=""
        for a in "$@"; do
            case "$a" in ''|*[!0-9]*) PATTERN="$a" ;; *) N="$a" ;; esac
        done
        PATTERN_ARG=""
        [ -z "$PATTERN" ] || PATTERN_ARG="$PATTERN"
        "$NM" -S -C -l "$ELF" | python "$ROOT/tools/symtool.py" symbols "$ROOT" "$N" ${PATTERN_ARG:+"$PATTERN_ARG"}
        ;;
    sections)
        # Name, size, address in memory (VMA). Empty and debug-info sections are left out.
        printf '%-22s %10s  %s\n' "section" "bytes" "address"
        "$OBJDUMP" -h "$ELF" | awk '/^ +[0-9]+ / && $3 != "00000000" && $4 != "00000000" {print $2, $3, $4}' \
            | while read -r name size addr; do printf '%-22s %10d  0x%s\n' "$name" "$((16#$size))" "$addr"; done
        ;;

    size-save)
        NAME="${1:-base}"
        mkdir -p "$SNAP_DIR"
        cp "$MAP" "$SNAP_DIR/$NAME.map"
        echo "Saved as '$NAME'. Change the code, then: ./analyze.sh $APP size-diff $NAME"
        ;;
    size-diff)
        NAME="${1:-base}"
        [ -f "$SNAP_DIR/$NAME.map" ] || fail "No snapshot '$NAME'. Run first: ./analyze.sh $APP size-save $NAME"
        python -m esp_idf_size --archives --diff "$SNAP_DIR/$NAME.map" "$MAP"
        ;;

    asm)
        [ $# -ge 1 ] || fail "Give a function name, e.g.: ./analyze.sh $APP asm app_main"
        OUT="$("$OBJDUMP" -d -S -C --no-show-raw-insn --disassemble="$1" "$ELF" | sed -n '/^[0-9a-f]* <.*>:$/,$p')"
        [ -n "$OUT" ] || fail "No function '$1' in the binary. It may be inlined or unused; search with: ./analyze.sh $APP symbols 20 $1"
        printf '%s\n' "$OUT"
        ;;
    asm-file)
        [ $# -ge 1 ] || fail "Give a source file, e.g.: ./analyze.sh $APP asm-file main.c"
        OBJ="$(find_obj "$1")"
        echo "Object file: $OBJ"
        # -r shows relocations: calls and addresses are not filled in until link time.
        "$OBJDUMP" -d -S -r -C --no-show-raw-insn "$OBJ"
        ;;
    where)
        [ $# -ge 1 ] || fail "Give a symbol name, e.g.: ./analyze.sh $APP where app_main"
        "$NM" -S -C -l "$ELF" | python "$ROOT/tools/symtool.py" where "$ROOT" "$1" \
            || fail "No symbol '$1'. It may be inlined or unused; search with: ./analyze.sh $APP symbols 20 $1"
        SEC="$("$OBJDUMP" -t "$ELF" | awk -v s="$1" '$NF == s {print $(NF-2); exit}')"
        [ -z "$SEC" ] || echo "section $SEC"
        ;;
    stack)
        N="${1:-25}"
        echo "Stack bytes each function reserves for itself (its callees add their own):"
        # Xtensa: every function starts with "entry a1, <frame size>".
        "$OBJDUMP" -d -C --no-show-raw-insn "$ELF" \
            | awk '/^[0-9a-f]+ <.*>:$/ { name = $2; sub(/^</, "", name); sub(/>:$/, "", name) }
                   /[ \t]entry[ \t]+a1,/ { n = $NF; sub(/^.*,[ \t]*/, "", n); print n, name }' \
            | sort -rn | head -n "$N" | awk '{ size = $1; $1 = ""; printf "%6d %s\n", size, $0 }'
        ;;
    calls)
        [ $# -ge 1 ] || fail "Give a function name, e.g.: ./analyze.sh $APP calls app_main"
        OUT="$("$OBJDUMP" -d -C --no-show-raw-insn --disassemble="$1" "$ELF" | sed -n '/^[0-9a-f]* <.*>:$/,$p')"
        [ -n "$OUT" ] || fail "No function '$1' in the binary. It may be inlined or unused; search with: ./analyze.sh $APP symbols 20 $1"
        printf '%s\n' "$OUT" \
            | awk '/[ \t]call(x)?[0-9]+[ \t]/ { if (match($0, /<[^>]+>/)) print substr($0, RSTART + 1, RLENGTH - 2); else print "(indirect call through a register)" }' \
            | sort | uniq -c | sort -rn
        ;;
    strings)
        "$OBJDUMP" -s -j .flash.rodata "$ELF" >/dev/null 2>&1 || fail "No .flash.rodata section in $ELF"
        "${PREFIX}objcopy" -O binary -j .flash.rodata "$ELF" "$BUILD/rodata.bin"
        strings -n 6 "$BUILD/rodata.bin" | filter "$@"
        ;;

    config)
        grep '^CONFIG_' "$BUILD/../$( [ "$BUILD" = build ] && echo sdkconfig || echo "$BUILD/sdkconfig" )" 2>/dev/null \
            | filter "$@"
        ;;
    flags)
        [ $# -ge 1 ] || fail "Give a source file, e.g.: ./analyze.sh $APP flags main.c"
        python - "$BUILD/compile_commands.json" "$1" <<'PY'
import json, sys
hits = [e for e in json.load(open(sys.argv[1])) if e['file'].endswith('/' + sys.argv[2].lstrip('/'))]
if not hits:
    sys.exit(f"ERROR: '{sys.argv[2]}' is not compiled in this build.")
for e in hits:
    print(e['file'])
    print('  ' + '\n  '.join(e['command'].split()))
PY
        ;;
    components)
        python - "$BUILD/project_description.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
for name in sorted(d.get('build_components', [])):
    if name:
        print(name)
PY
        ;;

esac
