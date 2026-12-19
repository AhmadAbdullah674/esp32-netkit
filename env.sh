# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

# Activate the ESP-IDF environment in the current shell.
#
#   . ./env.sh
#
# Source it; do not execute it. Works in bash and zsh.

if [ -n "${BASH_SOURCE:-}" ]; then
    _ena_self="${BASH_SOURCE[0]}"
elif [ -n "${ZSH_VERSION:-}" ]; then
    _ena_self="${(%):-%x}"
else
    _ena_self="$0"
fi
_ena_root="$(cd "$(dirname "$_ena_self")" && pwd)"

if [ ! -f "$_ena_root/esp-idf/export.sh" ]; then
    echo "ESP-IDF is not installed. Run ./setup.sh first." >&2
    unset _ena_self _ena_root
    return 1 2>/dev/null || exit 1
fi

# The Python chosen by setup.sh must come first: ESP-IDF picks "python3" from PATH.
case ":$PATH:" in
    *":$_ena_root/.tools/bin:"*) ;;
    *) [ -d "$_ena_root/.tools/bin" ] && PATH="$_ena_root/.tools/bin:$PATH" ;;
esac
export PATH

. "$_ena_root/esp-idf/export.sh"
_ena_status=$?

unset _ena_self _ena_root
return $_ena_status 2>/dev/null || true
