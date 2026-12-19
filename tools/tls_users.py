#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""Say which code in a firmware opens TLS sessions, from the linker's map file.

    tools/tls_users.py build/<app>.map
    tools/tls_users.py build/<app>.map --delete FILE...

With CONFIG_MBEDTLS_DYNAMIC_BUFFER=y (tools/sdkconfig.many_tls) only the
kit's net_tls may open TLS sessions: in the pinned ESP-IDF version the option
is not memory-safe by itself, and net_tls is the only code that guards
against that (components/net_tls/net_tls_dynamic.c, docs/networking.md).
A build with the option runs this program on its map file right after
linking (tools/kit_tls_check.cmake) and stops if it finds anything else.

How it finds out: every TLS session of mbedTLS starts with
mbedtls_ssl_setup(), and the map file ends with a table that lists, for each
function, the object files that define or call it. Any object file there
that is not in the list below counts, also when the call is in a function
the linker dropped afterwards because nothing used it. So the check may stop
a build that links such code without ever running it; it does not let one
through. A second function is watched in the same way:
esp_wifi_sta_enterprise_enable(), without which the TLS code of
WPA2/WPA3-Enterprise Wi-Fi, linked into every app with Wi-Fi, never runs.

Exit code 0: nothing but net_tls. 1: something else, named in the message.
2: the map file could not be read as expected, so the answer is not known.
With --delete, the named files (the firmware) are removed unless the exit
code is 0, so that a build that was stopped leaves nothing to flash.
"""
import argparse
import os
import sys

# The object files that may define or call mbedtls_ssl_setup(). With the
# option on, ESP-IDF replaces the function by one of its own (linker option
# --wrap): callers are then listed under the name with __wrap_, and a call
# to __real_mbedtls_ssl_setup, mbedTLS's function, under the plain name.
TLS_SETUP = ('mbedtls_ssl_setup', '__wrap_mbedtls_ssl_setup')
TLS_SETUP_ALLOWED = (
    'libmbedtls.a(ssl_tls.c.obj)',              # mbedTLS: the function itself
    'libmbedtls.a(esp_ssl_tls.c.obj)',          # ESP-IDF: its replacement
    'libnet_tls.a(net_tls.c.obj)',              # the kit's TLS
    # TLS inside WPA2/WPA3-Enterprise Wi-Fi. This file is linked into every
    # app with Wi-Fi, but runs only after esp_wifi_sta_enterprise_enable(),
    # which is watched instead.
    'libwpa_supplicant.a(tls_mbedtls.c.obj)',
)
# The table names only the file that defines this function, unless the app
# calls it (also by its old name, esp_wifi_sta_wpa2_ent_enable). The kit's
# net_wifi does not: it connects with WPA2-Personal and WPA3-Personal.
ENTERPRISE = 'esp_wifi_sta_enterprise_enable'
ENTERPRISE_ALLOWED = ('libwpa_supplicant.a(esp_eap_client.c.obj)',)

WATCHED = dict.fromkeys(TLS_SETUP, TLS_SETUP_ALLOWED)
WATCHED[ENTERPRISE] = ENTERPRISE_ALLOWED

ADVICE = """\
That must not be combined with CONFIG_MBEDTLS_DYNAMIC_BUFFER=y (as in
tools/sdkconfig.many_tls), and a build with that option stops here. In this
ESP-IDF version the option is safe only for TLS connections opened by the
kit's net_tls, which guards against the option's memory-safety faults. Other
code that uses mbedTLS has no such guard: Espressif's esp-tls (behind
esp_http_client, esp_https_server, esp_websocket_client, MQTT), enterprise
Wi-Fi, or an app's own calls.

Two ways out:
  1. Switch the option off: take CONFIG_MBEDTLS_DYNAMIC_BUFFER=y out of the
     app's sdkconfig.defaults, then run ./run.sh <app> clean. An open TLS
     connection then takes about 20 KB more heap.
  2. Keep the option and open TLS connections through the kit only: net_tls,
     or net_http, net_ws, net_ws_h2, net_http_server, net_http2 and net_grpc
     on top of it (not their Espressif variants, tools/sdkconfig.espressif).
More: docs/networking.md and components/net_tls/net_tls_dynamic.c."""


class MapError(Exception):
    pass


def read_map(path):
    """Return (loaded_by, users) from a map file of GNU ld.

    loaded_by: for an object file taken from a library, the object file that
    needed it first. users: for each watched function, the object files that
    define or call it."""
    loaded_by, users, has_tls = {}, {}, False
    part, member, symbol = 'start', None, None
    with open(path, encoding='utf-8', errors='replace') as f:
        for raw in f:
            line = raw.rstrip()
            if line.startswith('Archive member included'):
                part = 'members'
            elif line.startswith('Cross Reference Table'):
                part = 'cref'
            elif part == 'members' and line:
                # "<object>", then "    <object that needed it> (<function>)"
                # or only "    (<function>)". Any other line ends the list.
                if line[0].isspace():
                    if member is not None:
                        loaded_by.setdefault(member, line.strip().rpartition(' (')[0])
                    member = None
                elif line.endswith(')'):
                    member = line
                else:
                    part = 'rest'
            elif part == 'cref' and line:
                # "<function>   <object>" and then "            <object>" for each further one.
                if not line[0].isspace():
                    symbol, _, line = line.partition(' ')
                obj = line.strip()
                has_tls = has_tls or 'libmbedtls.a(ssl_' in obj
                if symbol in WATCHED and obj:
                    users.setdefault(symbol, []).append(obj)
    if part != 'cref':
        raise MapError('it has no "Cross Reference Table" (written by the linker option --cref)')
    if has_tls and 'mbedtls_ssl_setup' not in users:
        raise MapError('mbedTLS is in the firmware, but mbedtls_ssl_setup() is not in the table')
    return loaded_by, users


def reason(obj, loaded_by):
    """The chain of object files that brought obj into the firmware, as lines."""
    lines, seen = [], {obj}
    while loaded_by.get(obj) and loaded_by[obj] not in seen:
        obj = loaded_by[obj]
        seen.add(obj)
        lines.append('      needed by ' + obj)
    return lines


def check(path):
    """Return the exit code for one map file, after printing what was found."""
    try:
        loaded_by, users = read_map(path)
    except (OSError, MapError) as e:
        print(f'ERROR: TLS check: cannot tell who opens TLS sessions from {path}: {e}', file=sys.stderr)
        return 2

    found = {}
    for symbol, allowed in WATCHED.items():
        for obj in users.get(symbol, []):
            if os.path.basename(obj) not in allowed:
                found.setdefault(obj, symbol)
    if not found:
        print(f'TLS check: no code other than net_tls opens TLS sessions ({os.path.basename(path)})')
        return 0

    out = [f'ERROR: TLS check failed for {path}:',
           "code other than the kit's net_tls opens TLS sessions.", '']
    for obj, symbol in found.items():
        what = 'calls mbedtls_ssl_setup()'
        if symbol == ENTERPRISE:
            what = f'switches on enterprise Wi-Fi ({ENTERPRISE}), which opens TLS sessions inside wpa_supplicant'
        out += [f'  {obj}', f'      {what}'] + reason(obj, loaded_by)
    out += ['', ADVICE]
    print('\n'.join(out), file=sys.stderr)
    return 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('map', help='the map file of an app, build/<app>.map')
    ap.add_argument('--delete', nargs='+', default=[], metavar='FILE',
                    help='files to remove unless the check passes (the firmware)')
    args = ap.parse_args()

    code = check(args.map)
    if code != 0:
        for path in args.delete:
            if os.path.exists(path):
                os.remove(path)
    return code


if __name__ == '__main__':
    sys.exit(main())
