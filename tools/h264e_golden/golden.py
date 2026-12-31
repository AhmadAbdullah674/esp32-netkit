#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""
golden.py - runs app_tests/main/test_h264e.c on this computer and has ffmpeg
decode every stream its tests make. It needs no board.

    python3 tools/h264e_golden/golden.py              this checkout
    python3 tools/h264e_golden/golden.py REPO         another checkout or worktree
    python3 tools/h264e_golden/golden.py --keep DIR   keep the programs, streams and pictures in DIR

What it does:

 1. Builds the test file and components/h264e/h264e.c with this computer's C
    compiler and the stand-in for Unity next to this script (unity.h,
    host.c), four times: with the checks for wrong memory use and undefined
    behaviour, plain `char` signed and unsigned (as on the ESP32), and
    without those checks at -O2, signed and unsigned again. The first two
    have h264e.c report every macroblock it sends (H264E_PROBE), from which
    host.c puts together the pictures a decoder must show.
 2. Runs the four programs. Every test must pass in each, and the four
    must write the same streams, byte for byte.
 3. Decodes every stream with ffmpeg: status 0, nothing printed, as many
    pictures as were encoded, and (except with the loop filter on) the same
    bytes as the pictures from step 1.
 4. If a golden test failed, prints the lines for the table GOLDEN in the
    test file. They are only worth taking if everything else here held,
    and tools/h264e_check.py passes.

It ends with status 0 if all tests passed and every stream held.
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
WARNINGS = ['-std=c11', '-Wall', '-Wextra', '-Wshadow']
CHECKS = ['-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined', '-DH264E_PROBE=host_probe']
BUILDS = (
    ('checked_signed', CHECKS + ['-fsigned-char']),
    ('checked_unsigned', CHECKS + ['-funsigned-char']),
    ('plain_signed', ['-O2', '-fsigned-char']),
    ('plain_unsigned', ['-O2', '-funsigned-char']),
)


def run(cmd):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)


def main():
    ap = argparse.ArgumentParser(description='Run test_h264e.c on this computer and check its streams with ffmpeg.')
    ap.add_argument('repo', nargs='?', default=os.path.dirname(os.path.dirname(HERE)),
                    help='the checkout or worktree to test (default: the one this script is in)')
    ap.add_argument('--keep', metavar='DIR', help='keep the programs, streams and pictures there')
    args = ap.parse_args()
    if shutil.which('ffmpeg') is None:
        sys.exit('golden: ffmpeg is needed')
    repo = os.path.abspath(args.repo)
    test = os.path.join(repo, 'app_tests', 'main', 'test_h264e.c')
    encoder = os.path.join(repo, 'components', 'h264e', 'h264e.c')
    include = os.path.join(repo, 'components', 'h264e', 'include')
    work = args.keep or tempfile.mkdtemp(prefix='h264e_golden_')
    os.makedirs(work, exist_ok=True)
    problems = []
    outputs = {}

    # ---- 1 and 2: build and run ----
    for name, flags in BUILDS:
        binary = os.path.join(work, name)
        streams = os.path.join(work, name + '_streams')
        shutil.rmtree(streams, ignore_errors=True)
        os.makedirs(streams)
        cc = os.environ.get('CC', 'cc')
        r = run([cc] + WARNINGS + flags + ['-I', HERE, '-I', include, '-o', binary, test, encoder,
                                           os.path.join(HERE, 'host.c')])
        if r.returncode != 0 or r.stderr.strip():
            sys.stderr.write(r.stderr.decode())
            sys.exit('golden: the build %s failed or gave warnings' % name)
        r = run([binary, streams])
        text = r.stdout.decode()
        outputs[name] = text
        total = re.search(r'(\d+) Tests (\d+) Failures', text)
        print('%-17s %s%s' % (name, total.group(0) if total else 'did not finish',
                              ('; ' + r.stderr.decode().strip().splitlines()[0]) if r.stderr.strip() else ''))
        if not total or r.stderr.strip():
            problems.append('%s did not run to its end' % name)
        elif total.group(2) != '0':
            problems.append('%s: %s tests failed' % (name, total.group(2)))

    first = BUILDS[0][0]
    for line in outputs[first].splitlines():
        if not line.startswith('PASS'):
            print('  ' + line)
    for name, _ in BUILDS[1:]:
        if outputs[name] != outputs[first]:
            problems.append('%s prints other results than %s' % (name, first))
            print('--- %s ---\n%s' % (name, outputs[name]))

    # The same streams from all four.
    manifest = [l.split(' ', 8) for l in open(os.path.join(work, first + '_streams', 'manifest.txt')).read().splitlines()]
    same = True
    for name, _ in BUILDS[1:]:
        other = open(os.path.join(work, name + '_streams', 'manifest.txt')).read().splitlines()
        if len(other) != len(manifest):
            problems.append('%s made %d streams, %s made %d' % (name, len(other), first, len(manifest)))
            same = False
            continue
        for m in manifest:
            a = open(os.path.join(work, first + '_streams', m[0] + '.h264'), 'rb').read()
            b = open(os.path.join(work, name + '_streams', m[0] + '.h264'), 'rb').read()
            if a != b:
                problems.append('stream %s differs between %s and %s' % (m[0], first, name))
                same = False
    if same:
        print('the %d streams are the same bytes in all %d builds' % (len(manifest), len(BUILDS)))

    # ---- 3: ffmpeg ----
    print('%-9s %-9s %4s %4s  %-26s %s' % ('stream', 'size', 'pics', 'lost', 'ffmpeg', 'test'))
    decoded_streams = decoded_pictures = 0
    for name, _ in BUILDS[:2]:
        streams = os.path.join(work, name + '_streams')
        for m in manifest:
            file, width, height, pictures, lost, deblock = m[0], int(m[1]), int(m[2]), int(m[3]), int(m[4]), m[6] == '1'
            if pictures == 0:
                continue
            stream = os.path.join(streams, file + '.h264')
            out = os.path.join(streams, file + '_decoded.yuv')
            r = run(['ffmpeg', '-hide_banner', '-loglevel', 'warning', '-y', '-i', stream, '-f', 'rawvideo', out])
            said = [l for l in r.stderr.decode(errors='replace').splitlines() if l.strip()]
            got = open(out, 'rb').read() if os.path.exists(out) else b''
            want = open(os.path.join(streams, file + '.yuv'), 'rb').read()
            frame = width * height * 3 // 2
            verdict = 'same pictures'
            if r.returncode != 0:
                verdict = 'FAILED: status %d' % r.returncode
            elif said:
                verdict = 'FAILED: ffmpeg said: ' + said[0]
            elif len(got) != pictures * frame:
                verdict = 'FAILED: %d pictures decoded' % (len(got) // frame)
            elif deblock:
                verdict = 'decoded (loop filter on)'
            elif got != want:
                at = next(i for i in range(len(got)) if got[i] != want[i])
                verdict = 'FAILED: picture %d differs at byte %d' % (at // frame, at % frame)
            if verdict.startswith('FAILED'):
                problems.append('%s, stream %s: %s' % (name, file, verdict))
            if name == first:
                decoded_streams += 1
                decoded_pictures += pictures
                print('%-9s %-9s %4d %4d  %-26s %s' % (file, '%dx%d' % (width, height), pictures, lost, verdict,
                                                       m[8][:64]))
    print('ffmpeg decoded %d streams with %d pictures, from each of the two checked builds' % (decoded_streams,
                                                                                              decoded_pictures))

    # ---- 4: the table ----
    rows = re.findall(r'stream ([A-Z]) differs from picture \d+ on; computed (\{[^}]*\})', outputs[first])
    if rows:
        clean = all('tests failed' in p for p in problems)
        print('\nLines for GOLDEN in app_tests/main/test_h264e.c%s:' % (
            '' if clean else ' (NOT to be taken: see the problems below)'))
        for letter, row in rows:
            print('    [STREAM_%s] = %s,' % (letter, row))
    if not args.keep:
        shutil.rmtree(work, ignore_errors=True)
    print('\ngolden: %s' % ('all held' if not problems else 'FAILED: ' + '; '.join(problems)))
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())
