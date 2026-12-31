#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""
h264e_check.py - checks the H.264 encoder of components/h264e on this
computer, against ffmpeg's decoder. It needs no board.

    python3 tools/h264e_check.py            all cases, about a minute
    python3 tools/h264e_check.py --quick    a few of them, a few seconds
    python3 tools/h264e_check.py --keep DIR keep the streams and pictures in DIR

What it does:

 1. Builds tools/h264e_check.c, which takes h264e.c in, with the C
    compiler of this computer: once with every warning on and with the
    checks for wrong memory use and undefined behaviour (plain `char`
    signed, as on this computer), once more with plain `char` unsigned, as
    it is on the ESP32.
 2. Asks that program to check the code tables against each other.
 3. For every case below: encodes pictures (from ffmpeg's test sources,
    or made here to reach rare codes), decodes the stream with ffmpeg, and
    compares. H.264 fixes the decoder to the last bit, so the decoder's
    pictures must be the same bytes as the pictures the encoder says a
    decoder will show. One wrong bit in a code, a prediction or a
    transform breaks that.
 4. Decodes some of the streams again with this computer's hardware
    decoder, where ffmpeg offers one, with the same demand.
 5. Says which entries of the code tables were used in streams that a
    decoder confirmed.

It ends with status 0 if everything held.

This is a check of the encoder's logic, not a test on the board: the
ESP32 runs the same C code, but its speed, its memory and its compiler
are not checked here.
"""

import argparse
import os
import random
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE = os.path.join(ROOT, 'tools', 'h264e_check.c')
INCLUDE = os.path.join(ROOT, 'components', 'h264e', 'include')

WARNINGS = ['-std=c11', '-Wall', '-Wextra', '-Wshadow', '-Wconversion', '-Werror']


def run(cmd, **kw):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, **kw)


def build(out, extra):
    cc = os.environ.get('CC', 'cc')
    r = run([cc] + WARNINGS + extra + ['-I', INCLUDE, '-o', out, SOURCE, '-lm'])
    if r.returncode != 0:
        sys.stderr.write(r.stderr.decode())
        sys.exit('h264e_check: the build failed')


# ---- Pictures -------------------------------------------------------------

def lavfi(path, source, width, height, frames, rate=5):
    """Pictures from one of ffmpeg's test sources, as raw YUYV."""
    r = run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi', '-i',
             '%s=size=%dx%d:rate=%d' % (source, width, height, rate), '-frames:v', str(frames),
             '-pix_fmt', 'yuyv422', '-f', 'rawvideo', path])
    if r.returncode != 0:
        sys.exit('h264e_check: ffmpeg made no pictures: ' + r.stderr.decode())


def tile(path, width, height, frames):
    """Pictures that take a coarse quantiser to the edge of the numbers a
    decoder may count with: black macroblocks beside ones filled with a
    harsh 4 x 4 pattern. An encoder that does not watch that range writes
    a stream which decoders that count in 16 bits show differently."""
    t = (255, 255, 0, 0, 198, 255, 255, 255, 133, 253, 4, 255, 0, 255, 255, 8)
    one = bytes(v for r in range(height) for c in range(width)
                for v in (0 if c % 32 < 16 else t[(r % 4) * 4 + c % 4], 128))
    with open(path, 'wb') as f:
        for _ in range(frames):
            f.write(one)


def patchwork(path, width, height, frames, seed):
    """Pictures made to reach codes that ordinary pictures seldom use.

    Every macroblock is one of several kinds (flat, a slope, stripes, a
    patchwork of 4 x 4 blocks that are flat, a little noisy, very noisy or
    hold a single dot), and from one picture to the next it is kept, or
    some of its quarters and its colour are changed a little or a lot, or
    it is made anew.
    """
    rnd = random.Random(seed)
    cw = width // 2
    y = [[128] * width for _ in range(height)]
    u = [[128] * cw for _ in range(height)]
    v = [[128] * cw for _ in range(height)]

    def clip(n):
        return 0 if n < 0 else 255 if n > 255 else n

    def fill4(x0, y0):
        kind = rnd.choice(('flat', 'flat', 'flat', 'weak', 'weak', 'strong', 'wild', 'dot', 'two'))
        base = rnd.randrange(256)
        for yy in range(y0, min(y0 + 4, height)):
            row = y[yy]
            for xx in range(x0, x0 + 4):
                if kind == 'flat':
                    row[xx] = base
                elif kind == 'weak':
                    row[xx] = clip(base + rnd.randint(-3, 3))
                elif kind == 'strong':
                    row[xx] = clip(base + rnd.randint(-40, 40))
                elif kind == 'wild':
                    row[xx] = rnd.choice((0, 255, rnd.randrange(256)))
                else:
                    row[xx] = base
        if kind in ('dot', 'two'):
            for _ in range(1 if kind == 'dot' else 2):
                yy, xx = y0 + rnd.randrange(4), x0 + rnd.randrange(4)
                if yy < height:
                    y[yy][xx] = clip(base + rnd.choice((-1, 1)) * rnd.choice((2, 4, 9, 30, 120)))

    def fill_luma(x0, y0):
        kind = rnd.choice(('flat', 'slope', 'rows', 'columns', 'patch', 'patch', 'patch', 'noise'))
        base, dx, dy = rnd.randrange(256), rnd.randint(-6, 6), rnd.randint(-6, 6)
        amp = rnd.choice((1, 2, 4, 10, 40, 127))
        if kind == 'patch':
            for by in range(0, 16, 4):
                for bx in range(0, 16, 4):
                    fill4(x0 + bx, y0 + by)
            return
        for yy in range(y0, min(y0 + 16, height)):
            row = y[yy]
            for xx in range(x0, x0 + 16):
                if kind == 'flat':
                    row[xx] = base
                elif kind == 'slope':
                    row[xx] = clip(base + dx * (xx - x0) + dy * (yy - y0))
                elif kind == 'rows':
                    row[xx] = clip(base + ((yy * 37) % 23) * amp // 8)
                elif kind == 'columns':
                    row[xx] = clip(base + ((xx * 29) % 19) * amp // 8)
                else:
                    row[xx] = clip(base + rnd.randint(-amp, amp))

    def fill_colour(x0, y0):
        # Every third row of macroblocks has no colour, like its neighbours: nothing is left to send of it.
        grey = (y0 // 16) % 3 == 1
        for plane in (u, v):
            kind = rnd.choice(('flat', 'flat', 'slope', 'weak', 'strong', 'rows', 'columns'))
            base, dx, dy = rnd.randrange(256), rnd.randint(-8, 8), rnd.randint(-4, 4)
            if grey:
                kind, base = 'flat', 128
            for yy in range(y0, min(y0 + 16, height)):
                row = plane[yy]
                for xx in range(x0 // 2, x0 // 2 + 8):
                    if kind == 'flat':
                        row[xx] = base
                    elif kind == 'slope':
                        row[xx] = clip(base + dx * (xx - x0 // 2) + dy * (yy - y0))
                    elif kind == 'weak':
                        row[xx] = clip(base + rnd.randint(-3, 3))
                    elif kind == 'strong':
                        row[xx] = clip(base + rnd.randint(-60, 60))
                    elif kind == 'rows':
                        row[xx] = clip(base + ((yy // 2) % 4) * 20)
                    else:
                        row[xx] = clip(base + (xx % 4) * 20)

    def touch_luma(x0, y0):
        """Change some quarters of a macroblock, by a little or by a lot."""
        for q in range(4):
            if rnd.random() < 0.5:
                continue
            qx, qy = x0 + (q & 1) * 8, y0 + (q >> 1) * 8
            how = rnd.choice(('shift', 'weak', 'strong', 'dot', 'new'))
            amount = rnd.choice((-30, -6, -2, 2, 6, 30))
            for by in range(0, 8, 4):
                for bx in range(0, 8, 4):
                    if how == 'new':
                        fill4(qx + bx, qy + by)
                        continue
                    if how == 'dot' and rnd.random() < 0.5:
                        continue
                    for yy in range(qy + by, min(qy + by + 4, height)):
                        row = y[yy]
                        for xx in range(qx + bx, qx + bx + 4):
                            if how == 'shift':
                                row[xx] = clip(row[xx] + amount)
                            elif how == 'weak':
                                row[xx] = clip(row[xx] + rnd.randint(-4, 4))
                            elif how == 'strong':
                                row[xx] = clip(row[xx] + rnd.randint(-50, 50))
                    if how == 'dot':
                        yy, xx = qy + by + rnd.randrange(4), qx + bx + rnd.randrange(4)
                        if yy < height:
                            y[yy][xx] = clip(y[yy][xx] + rnd.choice((-1, 1)) * rnd.choice((6, 20, 90)))

    def touch_colour(x0, y0):
        how = rnd.choice(('none', 'none', 'shift', 'shift', 'weak', 'strong'))
        if (y0 // 16) % 3 == 1:
            how = 'none'
        for plane in (u, v):
            amount = rnd.choice((-20, -5, 5, 20))
            if how == 'none' or rnd.random() < 0.3:
                continue
            for yy in range(y0, min(y0 + 16, height)):
                row = plane[yy]
                for xx in range(x0 // 2, x0 // 2 + 8):
                    if how == 'shift':
                        row[xx] = clip(row[xx] + amount)
                    elif how == 'weak':
                        row[xx] = clip(row[xx] + rnd.randint(-5, 5))
                    else:
                        row[xx] = clip(row[xx] + rnd.randint(-70, 70))

    with open(path, 'wb') as f:
        for n in range(frames):
            for y0 in range(0, height, 16):
                for x0 in range(0, width, 16):
                    what = 'new' if n == 0 else rnd.choice(('keep', 'keep', 'touch', 'touch', 'touch', 'new'))
                    if what == 'new':
                        fill_luma(x0, y0)
                        fill_colour(x0, y0)
                    elif what == 'touch':
                        touch_luma(x0, y0)
                        touch_colour(x0, y0)
            out = bytearray(width * height * 2)
            for yy in range(height):
                line = out[yy * width * 2:(yy + 1) * width * 2]
                line[0::2] = bytes(y[yy])
                line[1::4] = bytes(u[yy])
                line[3::4] = bytes(v[yy])
                out[yy * width * 2:(yy + 1) * width * 2] = line
            f.write(out)


# ---- One case -------------------------------------------------------------

class Result:
    pass


def decode(stream, out, hardware=False, plain_c=False):
    """Decode with ffmpeg to raw 4:2:0. Returns what ffmpeg complained of.
    plain_c: without the processor's vector instructions, which makes
    ffmpeg count the transform in 32 bits where it otherwise uses 16."""
    for sync in (['-fps_mode', 'passthrough'], ['-vsync', '0']):
        cmd = ['ffmpeg', '-hide_banner', '-loglevel', 'warning', '-y']
        if plain_c:
            cmd += ['-cpuflags', '0']
        if hardware:
            cmd += ['-hwaccel', 'videotoolbox']
        cmd += ['-i', stream] + sync
        if hardware:
            cmd += ['-pix_fmt', 'yuvj420p']
        cmd += ['-f', 'rawvideo', out]
        r = run(cmd)
        text = r.stderr.decode(errors='replace')
        if 'fps_mode' not in text and 'Unrecognized option' not in text:
            break
    lines = [l for l in text.splitlines() if l.strip() and 'deprecated pixel format' not in l]
    return r.returncode, lines


def psnr(a, b):
    import math
    error = sum((p - q) * (p - q) for p, q in zip(a, b))
    return 99.0 if error == 0 else 10 * math.log10(65025.0 * len(a) / error)


def case(binary, work, name, source, width, height, options, hardware=False, both=False):
    res = Result()
    res.name, res.options, res.problems, res.cover = name, options, [], set()
    stream = os.path.join(work, name + '.h264')
    shown = os.path.join(work, name + '_shown.yuv')
    decoded = os.path.join(work, name + '_decoded.yuv')
    r = run([binary, source, str(width), str(height), stream, shown] + options)
    if r.returncode != 0:
        res.problems.append('the encoder failed: ' + (r.stderr.decode(errors='replace').strip() or str(r.returncode)))
        return res
    res.pictures = []
    res.psnr = res.total = 0
    for line in r.stdout.decode().splitlines():
        w = line.split()
        if w[0] == 'picture':
            res.pictures.append({w[i]: int(w[i + 1]) for i in range(3, len(w), 2)})
            res.pictures[-1]['key'] = w[2] == 'key'
        elif w[0] == 'total':
            res.total = int(w[1])
        elif w[0] == 'psnr':
            res.psnr = float(w[1])
        elif w[0] == 'cover':
            res.cover.add((int(w[1]), int(w[2]), int(w[3])))
    status, complaints = decode(stream, decoded)
    if status != 0 or complaints:
        res.problems.append('ffmpeg: ' + (complaints[0] if complaints else 'status %d' % status))
    a, b = open(shown, 'rb').read(), open(decoded, 'rb').read() if os.path.exists(decoded) else b''
    frame = width * height * 3 // 2
    res.same = a == b
    if 'deblock=1' in options:
        # The decoder smooths the block edges after the encoder's last look,
        # so the pictures differ; they must still be about as close.
        if len(a) != len(b):
            res.problems.append('the decoder made %d pictures of %d' % (len(b) // frame, len(a) // frame))
        else:
            luma = width * height
            src = open(source, 'rb').read()
            src_y = b''.join(src[n * luma * 2:(n + 1) * luma * 2:2] for n in range(len(a) // frame))
            dec_y = b''.join(b[n * frame:n * frame + luma] for n in range(len(a) // frame))
            res.psnr_filtered = psnr(src_y, dec_y)
            if res.psnr_filtered < res.psnr - 3:
                res.problems.append('with the loop filter %.1f dB, without %.1f' % (res.psnr_filtered, res.psnr))
    elif not res.same:
        if len(a) != len(b):
            res.problems.append('the decoder made %d pictures of %d' % (len(b) // frame, len(a) // frame))
        else:
            first = next(i for i in range(len(a)) if a[i] != b[i])
            res.problems.append('picture %d differs from what the encoder expects, first at byte %d of it'
                                % (first // frame, first % frame))
    if both and not res.problems:
        other = os.path.join(work, name + '_plain_c.yuv')
        status, complaints = decode(stream, other, plain_c=True)
        c = open(other, 'rb').read() if os.path.exists(other) else b''
        if status != 0 or c != b:
            res.problems.append('ffmpeg shows other pictures when it counts in 32 bits: the stream leaves the range '
                                'of numbers the standard allows')
    if hardware and not res.problems:
        hw = os.path.join(work, name + '_hardware.yuv')
        status, complaints = decode(stream, hw, hardware=True)
        c = open(hw, 'rb').read() if os.path.exists(hw) else b''
        res.hardware = status == 0 and c == b
        if not res.hardware:
            res.problems.append('the hardware decoder shows other pictures than ffmpeg' if status == 0
                                else 'the hardware decoder failed')
    if not res.problems:
        res.confirmed = res.cover if 'deblock=1' not in options else set()
    return res


def expect(res, what, ok):
    if not ok:
        res.problems.append(what)


# ---- Which codes there are --------------------------------------------------

def all_codes():
    """Every entry of the tables in h264e.c, as h264e_check prints them."""
    codes = {}
    for t in range(4):
        codes.update({(t, total, ones): 'coeff_token, table %d: %d values, %d ones at the end' % (t, total, ones)
                      for total in range(17) for ones in range(min(total, 3) + 1)})
    codes.update({(4, total, ones): 'coeff_token of chroma DC: %d values, %d ones' % (total, ones)
                  for total in range(5) for ones in range(min(total, 3) + 1)})
    codes.update({(5, total, zeros): 'total_zeros: %d values, %d zeros' % (total, zeros)
                  for total in range(1, 16) for zeros in range(17 - total)})
    codes.update({(6, total, zeros): 'total_zeros of chroma DC: %d values, %d zeros' % (total, zeros)
                  for total in range(1, 4) for zeros in range(5 - total)})
    codes.update({(7, t, r): 'run_before with %s zeros left: %d' % ('7 or more' if t == 6 else str(t + 1), r)
                  for t in range(7) for r in range(15 if t == 6 else t + 2)})
    codes.update({(8, s, p): 'level with suffix length %d: prefix %d' % (s, p) for s in range(7) for p in range(16)})
    for p in (0, 1):
        where = 'another' if p else 'a key'
        codes.update({(9, m, p): 'intra macroblock in %s picture: luma mode %d, chroma values %d, luma values %s'
                      % (where, m % 4, m // 4 % 3, 'yes' if m >= 12 else 'no') for m in range(24)})
        codes.update({(9, 24 + m, p): 'chroma mode %d in %s picture' % (m, where) for m in range(4)})
        codes[(9, 28, p)] = 'plain samples in %s picture' % where
    codes.update({(10, cbp, 0): 'coded_block_pattern %d of an inter macroblock' % cbp for cbp in range(1, 48)})
    return codes


# ---- All cases ------------------------------------------------------------

def main():
    ap = argparse.ArgumentParser(description='Check the encoder of components/h264e against ffmpeg.')
    ap.add_argument('--quick', action='store_true', help='a few cases only')
    ap.add_argument('--keep', metavar='DIR', help='keep the streams and pictures there')
    args = ap.parse_args()
    if shutil.which('ffmpeg') is None:
        sys.exit('h264e_check: ffmpeg is needed (it is the decoder the encoder is checked against)')

    work = args.keep or tempfile.mkdtemp(prefix='h264e_check_')
    os.makedirs(work, exist_ok=True)
    checked = os.path.join(work, 'h264e_check')
    as_on_esp32 = os.path.join(work, 'h264e_check_unsigned')
    build(checked, ['-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined', '-fsigned-char'])
    build(as_on_esp32, ['-O2', '-funsigned-char'])

    failed = []
    r = run([checked, 'tables'])
    print(r.stdout.decode().splitlines()[-1])
    if r.returncode != 0:
        failed.append('the code tables')
        sys.stdout.write(r.stdout.decode())

    hw = 'videotoolbox' in run(['ffmpeg', '-hide_banner', '-hwaccels']).stdout.decode()
    quick = args.quick
    src = {}

    def pictures(kind, width, height, frames, seed=1):
        key = (kind, width, height, frames, seed)
        if key not in src:
            path = os.path.join(work, '%s_%dx%d_%d_%d.yuyv' % (kind, width, height, frames, seed))
            if kind == 'patchwork':
                patchwork(path, width, height, frames, seed)
            elif kind == 'tile':
                tile(path, width, height, frames)
            else:
                lavfi(path, kind, width, height, frames)
            src[key] = path
        return src[key]

    results = []

    def go(name, kind, width, height, frames, options, binary=checked, hardware=False, seed=1, both=False):
        res = case(binary, work, name, pictures(kind, width, height, frames, seed), width, height, options,
                   hardware and hw, both)
        results.append(res)
        return res

    # Ordinary pictures at every strength of the quantiser, with and without the last picture.
    for qp in ((26,) if quick else (10, 14, 20, 26, 32, 38, 44, 51)):
        go('bars_ref_qp%d' % qp, 'testsrc2', 160, 120, 12, ['qp=%d' % qp, 'ref=1'], hardware=qp == 26)
        go('bars_noref_qp%d' % qp, 'testsrc2', 160, 120, 12, ['qp=%d' % qp, 'ref=0'])
    # Other sizes: the smallest, heights that are and are not a multiple of 16, a large one.
    for width, height, frames in ((16, 16, 6), (64, 48, 6), (176, 144, 6), (320, 240, 6), (640, 480, 3)):
        if quick and width > 176:
            continue
        go('size_%dx%d_ref' % (width, height), 'testsrc2', width, height, frames, ['ref=1'], hardware=width == 320)
        go('size_%dx%d_noref' % (width, height), 'testsrc2', width, height, frames, ['ref=0', 'threshold=2'])
    # A scene in which little moves, and one in which everything does.
    r = go('still_ref', 'smptebars', 160, 120, 10, ['ref=1'])
    # The picture after the key picture may still mend what the key picture rounded off.
    expect(r, 'a picture that did not change was not skipped whole',
           all(p['skipped'] == 80 for p in r.pictures[3:]) and all(p['bytes'] < 40 for p in r.pictures[1:]))
    r = go('still_noref', 'smptebars', 160, 120, 10, ['ref=0', 'threshold=2'])
    expect(r, 'a picture that did not change was not skipped whole',
           all(p['skipped'] == 80 for p in r.pictures[1:]))
    go('zoom_ref', 'mandelbrot', 160, 120, 20, ['ref=1', 'key=8'], hardware=True)
    go('zoom_noref', 'mandelbrot', 160, 120, 20, ['ref=0', 'key=8', 'threshold=1'])
    # A camera: a scene with noise on it. With the last picture kept, the noise must not be sent.
    r = go('noisy_ref', 'smptebars', 160, 120, 10, ['ref=1', 'noise=2', 'qp=28'])
    expect(r, 'noise of 2 was sent as change', sum(p['skipped'] for p in r.pictures[1:]) >= 9 * 70)
    go('noisy_noref', 'smptebars', 160, 120, 10, ['ref=0', 'noise=2', 'threshold=3'])
    # The loop filter, which only an encoder without the last picture can leave on.
    go('filter_qp26', 'testsrc2', 160, 120, 12, ['ref=0', 'deblock=1', 'qp=26'])
    go('filter_qp38', 'mandelbrot', 160, 120, 12, ['ref=0', 'deblock=1', 'qp=38', 'threshold=1'])
    # Pictures no code can shorten: plain samples must take over.
    for ref in (1, 0):
        r = go('plain_ref%d' % ref, 'testsrc2', 64, 48, 5, ['ref=%d' % ref, 'qp=10', 'noise=120'])
        expect(r, 'no macroblock went as plain samples', sum(p['plain'] for p in r.pictures) > 0)
    # A buffer that is too small: the picture must fit all the same, and mend itself.
    for ref in (1, 0):
        r = go('squeezed_ref%d' % ref, 'testsrc2', 160, 120, 8, ['ref=%d' % ref, 'cap=900', 'qp=20', 'key=4'])
        expect(r, 'a picture is larger than its buffer', all(p['bytes'] <= 900 for p in r.pictures))
        expect(r, 'nothing was squeezed', sum(p['squeezed'] for p in r.pictures) > 0)
    r = go('smallest_buffer', 'testsrc2', 160, 120, 4, ['ref=1', 'cap=304', 'key=2'])
    expect(r, 'a picture is larger than its buffer', all(p['bytes'] <= 304 for p in r.pictures))
    # A size to aim for: the quantiser must rise until the pictures fit, and stay in its limits.
    r = go('rate', 'mandelbrot', 160, 120, 40, ['ref=1', 'qp=20', 'qp_max=40', 'bytes=700', 'key=100'])
    late = [p for p in r.pictures[20:]]
    expect(r, 'the pictures stay over the size aimed for: %s' % [p['bytes'] for p in late],
           sum(p['bytes'] for p in late) / max(len(late), 1) < 2 * 700)
    expect(r, 'the quantiser left its limits', all(20 <= p['qp'] <= 40 for p in r.pictures))
    # Pictures made to reach the rare codes, at several strengths.
    seeds = (1,) if quick else (1, 2, 3)
    for seed in seeds:
        for qp in ((12, 30) if quick else (10, 12, 16, 22, 30, 40)):
            go('patch%d_ref_qp%d' % (seed, qp), 'patchwork', 96, 80, 14, ['ref=1', 'qp=%d' % qp, 'key=7'], seed=seed)
            go('patch%d_noref_qp%d' % (seed, qp), 'patchwork', 96, 80, 14, ['ref=0', 'qp=%d' % qp, 'key=7'], seed=seed)
    # The coarsest quantisers, with pictures that would leave the range of numbers a decoder may
    # count with: ffmpeg must show the same whether it counts in 16 bits or in 32.
    for qp in ((50,) if quick else (42, 45, 48, 49, 50, 51)):
        go('range_ref_qp%d' % qp, 'tile', 64, 32, 3, ['qp=%d' % qp, 'ref=1'], both=True)
        go('range_noref_qp%d' % qp, 'tile', 64, 32, 3, ['qp=%d' % qp, 'ref=0'], both=True)
        if not quick:
            go('patch_qp%d' % qp, 'patchwork', 96, 80, 14, ['ref=1', 'qp=%d' % qp, 'key=7'], seed=4, both=True)
    # Plain `char` as on the ESP32: the same bytes must come out.
    for name, kind, options in (('unsigned_ref', 'testsrc2', ['ref=1', 'qp=22']),
                                ('unsigned_noref', 'mandelbrot', ['ref=0', 'qp=30', 'threshold=1'])):
        a = go(name, kind, 160, 120, 8, options, binary=as_on_esp32)
        b = go(name + '_signed', kind, 160, 120, 8, options)
        same = open(os.path.join(work, name + '.h264'), 'rb').read() == \
            open(os.path.join(work, name + '_signed.h264'), 'rb').read()
        expect(a, 'the stream differs between signed and unsigned char', same)

    # ---- Report ----
    print('%-24s %-34s %8s %7s  %s' % ('case', 'settings', 'bytes', 'dB', 'result'))
    confirmed = set()
    for res in results:
        confirmed |= getattr(res, 'confirmed', set())
        verdict = 'same pictures' if getattr(res, 'same', False) else 'decoded'
        if getattr(res, 'hardware', False):
            verdict += ', hardware too'
        if res.problems:
            verdict = 'FAILED: ' + '; '.join(res.problems)
            failed.append(res.name)
        print('%-24s %-34s %8d %7.2f  %s' % (res.name, ' '.join(res.options), getattr(res, 'total', 0),
                                              getattr(res, 'psnr', 0), verdict))
    codes = all_codes()
    missing = sorted(set(codes) - confirmed)
    print('code table entries used in streams the decoder confirmed: %d of %d'
          % (len(codes) - len(missing), len(codes)))
    for m in missing:
        print('  not reached: ' + codes[m])
    unknown = sorted(confirmed - set(codes))
    if unknown:
        print('  entries that should not exist: %s' % unknown)
        failed.append('code table entries')
    if not args.keep:
        shutil.rmtree(work, ignore_errors=True)
    print('h264e_check: %d cases, %s' % (len(results), 'all held' if not failed else 'FAILED: ' + ', '.join(failed)))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
