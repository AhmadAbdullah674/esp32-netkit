#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
#
# One-command setup for esp32-netkit.
#
#   ./setup.sh              install ESP-IDF and the esp32 toolchain, fetch the
#                           third-party code, make the tools' Python environment
#   ./setup.sh esp32,esp32s3   install toolchains for several chips
#   ./setup.sh apply-patch  only apply the kit's corrections to ESP-IDF
#                           (tools/patches/*.patch); the full setup does it too.
#                           With IDF_PATH set, that ESP-IDF is patched and not
#                           the one in esp-idf/.
#
# Safe to run again: finished steps are skipped.
# Works with bash 3.2 (macOS default).

set -eu

IDF_VERSION="v6.0.3"
IDF_REPO="https://github.com/espressif/esp-idf.git"
# Third-party code, one per line: <folder under third_party/> <git tag> <repo>,
# and the word "submodules" if its git submodules are needed too.
# An ESP-IDF component (littlefs) is also named in KIT_THIRD_PARTY in
# tools/kit.cmake; a plain C library (nghttp2, nanopb) has a folder in
# components/ that says how to build it. Of esp32-camera only the OV2640
# register tables are used, by components/arducam.
THIRD_PARTY="
littlefs v1.23.4 https://github.com/joltwallet/esp_littlefs.git submodules
nghttp2 v1.71.0 https://github.com/nghttp2/nghttp2.git
nanopb nanopb-0.4.9.3 https://github.com/nanopb/nanopb.git
esp32-camera v2.2.0 https://github.com/espressif/esp32-camera.git
"
# Python packages for nanopb's generator (apps with .proto files) and for the
# HTTP/2 and gRPC test servers in tools/. They go into .tools/kit_env.
KIT_ENV_PACKAGES="grpcio==1.86.1 grpcio-tools==1.86.1 protobuf==7.37.0 h2==4.4.1"
PY_MIN_MINOR=10          # ESP-IDF v6.0.3 needs Python 3.10+
PYENV_PY="3.12"          # version installed through pyenv when none is found
TARGETS="${1:-esp32}"

ROOT="$(cd "$(dirname "$0")" && pwd)"
IDF_DIR="$ROOT/esp-idf"
TOOLS_BIN="$ROOT/.tools/bin"

say()  { printf '\n==> %s\n' "$*"; }
fail() { printf '\nERROR: %s\n' "$*" >&2; exit 1; }

# Apply every tools/patches/*.patch to the ESP-IDF in $1. They are
# corrections that the pinned version does not have yet; each file says in
# its first lines what it is for. A patch that is in already is skipped, so
# this can run any number of times. One that does not fit stops the script:
# the builds that need it would otherwise go on without it.
apply_patches() {
    idf="$1"
    for patch in "$ROOT"/tools/patches/*.patch; do
        [ -e "$patch" ] || continue
        name="$(basename "$patch")"
        if git -C "$idf" apply --reverse --check "$patch" 2>/dev/null; then
            echo "Already applied: $name"
        elif git -C "$idf" apply --check "$patch" 2>/dev/null; then
            git -C "$idf" apply "$patch"
            echo "Applied: $name"
        else
            fail "tools/patches/$name does not fit the ESP-IDF in $idf.
It was written for $IDF_VERSION. If that code has changed, the patch may not be needed any more: see the first lines of the file."
        fi
    done
}

if [ "${1:-}" = "apply-patch" ]; then
    idf="${IDF_PATH:-$IDF_DIR}"
    [ -d "$idf/.git" ] || fail "No ESP-IDF in $idf. Run ./setup.sh first."
    say "Applying the patches in tools/patches/ to $idf"
    apply_patches "$idf"
    exit 0
fi

case "$ROOT" in
    *" "*) fail "The repo path contains a space ($ROOT). ESP-IDF does not support that; move the repo." ;;
esac

# ---------------------------------------------------------------- OS packages
OS="$(uname -s)"
say "Checking system packages ($OS)"

missing=""
for tool in git cmake ninja; do
    command -v "$tool" >/dev/null 2>&1 || missing="$missing $tool"
done

if [ -n "$missing" ]; then
    case "$OS" in
        Darwin)
            command -v brew >/dev/null 2>&1 || fail "Missing:$missing. Install Homebrew (https://brew.sh), then run this script again."
            say "Installing with Homebrew:$missing"
            # shellcheck disable=SC2086
            brew install $missing
            ;;
        Linux)
            fail "Missing:$missing. On Debian/Ubuntu run:
  sudo apt-get install git wget flex bison gperf python3 python3-pip python3-venv cmake ninja-build ccache libffi-dev libssl-dev dfu-util libusb-1.0-0
then run this script again."
            ;;
        *) fail "Unsupported OS: $OS. Use macOS or Linux (on Windows, use WSL2)." ;;
    esac
fi

# --------------------------------------------------------------------- Python
py_ok() {
    "$1" -c "import sys; sys.exit(0 if sys.version_info >= (3, $PY_MIN_MINOR) else 1)" >/dev/null 2>&1
}

find_python() {
    # A choice saved by an earlier run wins.
    if [ -x "$TOOLS_BIN/python3" ] && py_ok "$TOOLS_BIN/python3"; then
        echo "$TOOLS_BIN/python3"; return 0
    fi
    # pyenv versions, whether or not pyenv is set up in this shell
    if command -v pyenv >/dev/null 2>&1; then
        for d in "$(pyenv root)"/versions/3.*; do
            if [ -x "$d/bin/python3" ] && py_ok "$d/bin/python3"; then echo "$d/bin/python3"; return 0; fi
        done
    fi
    for c in python3 python3.13 python3.12 python3.11 python3.10; do
        p="$(command -v "$c" 2>/dev/null || true)"
        if [ -n "$p" ] && py_ok "$p"; then echo "$p"; return 0; fi
    done
    return 1
}

say "Looking for Python 3.$PY_MIN_MINOR or newer"
PYTHON="$(find_python || true)"

if [ -z "$PYTHON" ]; then
    if ! command -v pyenv >/dev/null 2>&1 && [ "$OS" = "Darwin" ] && command -v brew >/dev/null 2>&1; then
        say "No suitable Python found. Installing pyenv with Homebrew"
        brew install pyenv
    fi
    command -v pyenv >/dev/null 2>&1 || fail "No Python 3.$PY_MIN_MINOR+ found. Install one (for example with pyenv: https://github.com/pyenv/pyenv), then run this script again."

    say "Building Python $PYENV_PY with pyenv (takes a few minutes)"
    if [ "$OS" = "Darwin" ]; then
        # A non-Apple clang on PATH (e.g. Homebrew llvm) often cannot link against
        # the macOS SDK ("ld: library 'System' not found"). Use Apple's compiler.
        env -u LDFLAGS -u CPPFLAGS CC=/usr/bin/clang SDKROOT="$(xcrun --show-sdk-path)" pyenv install -s "$PYENV_PY"
    else
        pyenv install -s "$PYENV_PY"
    fi
    PYTHON="$(find_python || true)"
    [ -n "$PYTHON" ] || fail "pyenv finished but no Python 3.$PY_MIN_MINOR+ was found. See the pyenv output above."
fi

# ESP-IDF looks for "python3" on PATH. Pin the chosen interpreter there so the
# installer, env.sh and later shells all use the same one.
# sys.executable resolves pyenv shims but keeps stable paths (no versioned Cellar path).
PYTHON_REAL="$("$PYTHON" -c 'import sys; print(sys.executable)')"
mkdir -p "$TOOLS_BIN"
# Not when the choice is the link saved by an earlier run: it would then
# point at itself.
if [ "$PYTHON_REAL" != "$TOOLS_BIN/python3" ]; then
    ln -sf "$PYTHON_REAL" "$TOOLS_BIN/python3"
fi
export PATH="$TOOLS_BIN:$PATH"
echo "Using $("$TOOLS_BIN/python3" --version) at $PYTHON_REAL"

# -------------------------------------------------------------------- ESP-IDF
if [ -d "$IDF_DIR/.git" ]; then
    have="$(git -C "$IDF_DIR" describe --tags --exact-match 2>/dev/null || echo unknown)"
    if [ "$have" = "$IDF_VERSION" ]; then
        say "ESP-IDF $IDF_VERSION already present in esp-idf/"
    else
        fail "esp-idf/ holds version '$have', but this repo needs $IDF_VERSION. Remove or rename esp-idf/ and run this script again.
Afterwards run './run.sh <app> clean' for each app that was built with the other version (ESP32_GUIDE.md, section 8)."
    fi
    git -C "$IDF_DIR" submodule update --init --recursive --depth 1
elif [ -e "$IDF_DIR" ]; then
    fail "esp-idf/ exists but is not a git clone. Remove it and run this script again."
else
    say "Cloning ESP-IDF $IDF_VERSION into esp-idf/ (about 2 GB with submodules)"
    git clone -b "$IDF_VERSION" --depth 1 --recursive --shallow-submodules "$IDF_REPO" "$IDF_DIR"
fi

say "Applying the patches in tools/patches/ to esp-idf/"
apply_patches "$IDF_DIR"

say "Installing toolchains for: $TARGETS (stored in ~/.espressif)"
"$IDF_DIR/install.sh" "$TARGETS"

# -------------------------------------------------------- Third-party components
# Fetched once at a pinned version, so builds need no network and everyone
# gets the same code.
fetch_component() {
    name="$1"; tag="$2"; repo="$3"; submodules="${4:-}"
    dir="$ROOT/third_party/$name"
    if [ -d "$dir/.git" ]; then
        have="$(git -C "$dir" describe --tags --exact-match 2>/dev/null || echo unknown)"
        if [ "$have" = "$tag" ]; then
            say "$name $tag already present in third_party/$name/"
            [ -z "$submodules" ] || git -C "$dir" submodule update --init --recursive --depth 1
            return 0
        fi
        say "third_party/$name is at '$have'; replacing it with $tag"
        rm -rf "$dir"
    elif [ -e "$dir" ]; then
        fail "third_party/$name exists but is not a git clone. Remove it and run this script again."
    fi
    say "Fetching $name $tag into third_party/$name/"
    mkdir -p "$ROOT/third_party"
    if [ -n "$submodules" ]; then
        git -c advice.detachedHead=false clone -q -b "$tag" --depth 1 --recursive --shallow-submodules "$repo" "$dir"
    else
        git -c advice.detachedHead=false clone -q -b "$tag" --depth 1 "$repo" "$dir"
    fi
}

echo "$THIRD_PARTY" | while read -r tp_name tp_tag tp_repo tp_submodules; do
    [ -n "$tp_name" ] || continue
    fetch_component "$tp_name" "$tp_tag" "$tp_repo" "$tp_submodules"
done

# ------------------------------------------- Python for protobuf and HTTP/2 tools
# ESP-IDF's own Python environment pins protobuf to an old version, which the
# packages below do not work with, so they get a small environment of their
# own. Only apps with .proto files (examples 10 and 11, and the two test
# projects) and the HTTP/2 and gRPC test servers need it: if it cannot be
# made, the rest of the kit still works.
KIT_ENV="$ROOT/.tools/kit_env"
KIT_ENV_FAILED=""
if [ -x "$KIT_ENV/bin/python" ] && [ "$(cat "$KIT_ENV/packages.txt" 2>/dev/null)" = "$KIT_ENV_PACKAGES" ]; then
    say "Python environment for the protobuf and HTTP/2 tools already present in .tools/kit_env/"
else
    say "Making the Python environment for the protobuf and HTTP/2 tools in .tools/kit_env/"
    # shellcheck disable=SC2086
    if "$TOOLS_BIN/python3" -m venv --clear "$KIT_ENV" &&
       "$KIT_ENV/bin/python" -m pip install --quiet --disable-pip-version-check $KIT_ENV_PACKAGES; then
        echo "$KIT_ENV_PACKAGES" > "$KIT_ENV/packages.txt"
    else
        KIT_ENV_FAILED=1
    fi
fi
# The generator's first run writes a file of its own next to itself; do that
# now, so that builds only read it.
if [ -z "$KIT_ENV_FAILED" ] &&
   ! "$KIT_ENV/bin/python" "$ROOT/third_party/nanopb/generator/nanopb_generator.py" --version >/dev/null; then
    KIT_ENV_FAILED=1
fi
if [ -n "$KIT_ENV_FAILED" ]; then
    rm -f "$KIT_ENV/packages.txt"
    printf '\nWARNING: the Python environment for the protobuf and HTTP/2 tools could not be made\n'
    printf '(see the messages above). Apps with .proto files (examples 10_grpc and 11_protobuf,\n'
    printf 'app_tests and the integration tests) will not build until this step works;\n'
    printf 'everything else does.\n'
fi

# --------------------------------------------------------------------- Verify
say "Verifying"
# shellcheck disable=SC1091
( . "$ROOT/env.sh" >/dev/null && idf.py --version ) || fail "The environment did not activate. See the output above."

if [ "$OS" = "Linux" ] && ! id -nG | grep -qw dialout; then
    printf '\nNote: to flash without sudo, add yourself to the dialout group and log in again:\n  sudo usermod -aG dialout %s\n' "$USER"
fi

cat <<EOF

Setup complete.

Plug in the board, then build, flash and watch the first example:
    ./run.sh 01_hello              (Ctrl+] exits the monitor)

All apps:       ./run.sh list
All commands:   ./run.sh help
More:           README.md and ESP32_GUIDE.md

run.sh finds the serial port by itself; with several boards connected, set
ESPPORT=/dev/... in front of it. To use idf.py directly in a terminal, run
". ./env.sh" there first.
EOF
