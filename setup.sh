#!/usr/bin/env bash
# One-command setup for esp32-netkit.
#
#   ./setup.sh              install ESP-IDF and the esp32 toolchain
#   ./setup.sh esp32,esp32s3   install toolchains for several chips
#
# Safe to run again: finished steps are skipped.
# Works with bash 3.2 (macOS default).

set -eu

IDF_VERSION="v6.0"
IDF_REPO="https://github.com/espressif/esp-idf.git"
# Third-party components, one per line: <folder under third_party/> <git tag> <repo>.
# Add the folder name to KIT_THIRD_PARTY in tools/kit.cmake as well.
THIRD_PARTY="
littlefs v1.23.4 https://github.com/joltwallet/esp_littlefs.git
"
PY_MIN_MINOR=10          # ESP-IDF v6.0 needs Python 3.10+
PYENV_PY="3.12"          # version installed through pyenv when none is found
TARGETS="${1:-esp32}"

ROOT="$(cd "$(dirname "$0")" && pwd)"
IDF_DIR="$ROOT/esp-idf"
TOOLS_BIN="$ROOT/.tools/bin"

say()  { printf '\n==> %s\n' "$*"; }
fail() { printf '\nERROR: %s\n' "$*" >&2; exit 1; }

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
ln -sf "$PYTHON_REAL" "$TOOLS_BIN/python3"
export PATH="$TOOLS_BIN:$PATH"
echo "Using $("$TOOLS_BIN/python3" --version) at $PYTHON_REAL"

# -------------------------------------------------------------------- ESP-IDF
if [ -d "$IDF_DIR/.git" ]; then
    have="$(git -C "$IDF_DIR" describe --tags --exact-match 2>/dev/null || echo unknown)"
    if [ "$have" = "$IDF_VERSION" ]; then
        say "ESP-IDF $IDF_VERSION already present in esp-idf/"
    else
        fail "esp-idf/ holds version '$have', but this repo needs $IDF_VERSION. Remove or rename esp-idf/ and run this script again."
    fi
    git -C "$IDF_DIR" submodule update --init --recursive --depth 1
elif [ -e "$IDF_DIR" ]; then
    fail "esp-idf/ exists but is not a git clone. Remove it and run this script again."
else
    say "Cloning ESP-IDF $IDF_VERSION into esp-idf/ (about 2 GB with submodules)"
    git clone -b "$IDF_VERSION" --depth 1 --recursive --shallow-submodules "$IDF_REPO" "$IDF_DIR"
fi

say "Installing toolchains for: $TARGETS (stored in ~/.espressif)"
"$IDF_DIR/install.sh" "$TARGETS"

# -------------------------------------------------------- Third-party components
# Fetched once at a pinned version, so builds need no network and everyone
# gets the same code.
fetch_component() {
    name="$1"; tag="$2"; repo="$3"
    dir="$ROOT/third_party/$name"
    if [ -d "$dir/.git" ]; then
        have="$(git -C "$dir" describe --tags --exact-match 2>/dev/null || echo unknown)"
        if [ "$have" = "$tag" ]; then
            say "$name $tag already present in third_party/$name/"
            git -C "$dir" submodule update --init --recursive --depth 1
            return 0
        fi
        say "third_party/$name is at '$have'; replacing it with $tag"
        rm -rf "$dir"
    elif [ -e "$dir" ]; then
        fail "third_party/$name exists but is not a git clone. Remove it and run this script again."
    fi
    say "Fetching $name $tag into third_party/$name/"
    mkdir -p "$ROOT/third_party"
    git -c advice.detachedHead=false clone -q -b "$tag" --depth 1 --recursive --shallow-submodules "$repo" "$dir"
}

echo "$THIRD_PARTY" | while read -r tp_name tp_tag tp_repo; do
    [ -n "$tp_name" ] || continue
    fetch_component "$tp_name" "$tp_tag" "$tp_repo"
done

# --------------------------------------------------------------------- Verify
say "Verifying"
# shellcheck disable=SC1091
( . "$ROOT/env.sh" >/dev/null && idf.py --version ) || fail "The environment did not activate. See the output above."

if [ "$OS" = "Linux" ] && ! id -nG | grep -qw dialout; then
    printf '\nNote: to flash without sudo, add yourself to the dialout group and log in again:\n  sudo usermod -aG dialout %s\n' "$USER"
fi

cat <<EOF

Setup complete.

In every new terminal:
    . ./env.sh

Then, from a project folder such as hello_world/:
    idf.py -p <serial port> flash monitor      (Ctrl+] exits the monitor)

Serial ports:  ls /dev/tty.usbserial-* /dev/ttyUSB* 2>/dev/null
More commands: ESP32_GUIDE.md
EOF
