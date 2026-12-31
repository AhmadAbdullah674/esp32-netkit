#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""
h264e_pipeline_check.py - runs the whole video pipeline on this computer,
from frames to a .mp4 file, and checks the file with ffmpeg. It needs no
board.

    python3 tools/h264e_pipeline_check.py            all cases, about two minutes
    python3 tools/h264e_pipeline_check.py --keep DIR keep the files in DIR

tools/h264e_check.py checks the encoder (components/h264e) alone. This one
checks it where the board uses it: behind components/video, which decides
when a key picture is due, gives the encoder its memory and its buffer,
packs each picture into a fragment of MP4 (components/fmp4) and tells the
sink its size before its first byte.

What it does:

 1. Builds tools/h264e_pipeline_check.c with video_pipeline.c, fmp4.c,
    h264_ipcm.c and the test pattern of frame_src, with every warning on
    and with the checks for wrong memory use and undefined behaviour; and
    once more with plain `char` unsigned, as it is on the ESP32. That
    program stands in for the board's clock, for a sink (it writes the
    .mp4) and for malloc (it counts what the pipeline takes).
 2. For every case below, runs the pipeline for some pictures, from the
    board's test pattern or from one of ffmpeg's test sources, and demands:
      - ffmpeg decodes the file without a warning;
      - it holds as many pictures as the pipeline counted, of the sizes
        the sink was told, with rising times;
      - the key pictures are the ones the pipeline said, and where the
        case expects them (the first, every 50th, when a viewer comes,
        after a frame that failed);
      - every picture is close to the frame it was made of: 30 dB or
        better (PSNR), in brightness and in colour (not demanded where
        the case makes the encoder quantise coarsely or leave parts out);
      - where the encoder keeps the last picture: the decoder's pictures
        are the same bytes as the pictures the encoder says a decoder
        will show (without the last picture the decoder's loop filter is
        on, which the encoder does not follow, so only closeness can be
        demanded there);
      - the plain codec, as a control: the same bytes as the frames;
      - a viewer who joins late can start at any key picture;
      - all memory is given back, and it is as much as video_pipeline.h
        says.
 3. Decodes some files again with this computer's hardware decoder, where
    ffmpeg offers one, with the same result demanded.
 4. Hands recordings to the comparison of tools/frame_server.py --check,
    which must accept them against their own frames and refuse them
    against other frames.

It ends with status 0 if everything held.

This is a check of the logic, not a test on the board: the ESP32 runs the
same C code, but its speed, its memory, its compiler, its Wi-Fi and a
real camera are not checked here.
"""

import argparse
import contextlib
import io
import math
import os
import shutil
import subprocess
import sys
import tempfile

import frame_server             # tools/frame_server.py: what its --check compares

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
COMPONENTS = os.path.join(ROOT, 'components')
SOURCES = [os.path.join(ROOT, 'tools', 'h264e_pipeline_check.c')] + [os.path.join(COMPONENTS, *path) for path in (
    ('video', 'video_pipeline.c'), ('fmp4', 'fmp4.c'), ('h264_ipcm', 'h264_ipcm.c'),
    ('frame_src', 'frame_src_synth.c'), ('frame_src', 'frame_src.c'))]
INCLUDES = [os.path.join(COMPONENTS, name, 'include')
            for name in ('h264e', 'video', 'fmp4', 'h264_ipcm', 'frame_src', 'osal')]

WARNINGS = ['-std=c11', '-Wall', '-Wextra', '-Wshadow', '-Werror']
# Every file but h264e_pipeline_check.c gets its memory from that file, which counts it.
COUNTED = ['-D%s=h264e_pipeline_check_%s' % (name, name) for name in ('malloc', 'calloc', 'free')]

PSNR_MIN = 30.0
FRAGMENT_HEAD = 108             # FMP4_FRAGMENT_HEAD


def run(cmd, **kw):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, **kw)


def build(out, extra):
    cc = os.environ.get('CC', 'cc')
    cmd = [cc] + WARNINGS + COUNTED + extra
    for path in INCLUDES:
        cmd += ['-I', path]
    r = run(cmd + ['-o', out] + SOURCES + ['-lm'])
    if r.returncode != 0:
        sys.stderr.write(r.stderr.decode())
        sys.exit('h264e_pipeline_check: the build failed')


# ---- Pictures -------------------------------------------------------------

def lavfi(path, source, width, height, frames, rate=5):
    """Pictures from one of ffmpeg's test sources, as raw YUYV."""
    r = run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi', '-i',
             '%s=size=%dx%d:rate=%d' % (source, width, height, rate), '-frames:v', str(frames),
             '-pix_fmt', 'yuyv422', '-f', 'rawvideo', path])
    if r.returncode != 0:
        sys.exit('h264e_pipeline_check: ffmpeg made no pictures: ' + r.stderr.decode())


def decode(mp4, out, hardware=False):
    """Decode with ffmpeg to raw 4:2:0. Returns its status and what it complained of."""
    for sync in (['-fps_mode', 'passthrough'], ['-vsync', '0']):
        cmd = ['ffmpeg', '-hide_banner', '-loglevel', 'warning', '-nostdin', '-y']
        if hardware:
            cmd += ['-hwaccel', 'videotoolbox']
        cmd += ['-i', mp4] + sync
        if hardware:
            cmd += ['-pix_fmt', 'yuvj420p']
        cmd += ['-f', 'rawvideo', out]
        r = run(cmd)
        text = r.stderr.decode(errors='replace')
        if 'fps_mode' not in text and 'Unrecognized option' not in text:
            break
    lines = [l for l in text.splitlines() if l.strip() and 'deprecated pixel format' not in l]
    return r.returncode, lines


def probe(mp4):
    """What ffprobe says of the file: the stream in one line, and (time, size, key) of every picture."""
    r = run(['ffprobe', '-v', 'error', '-select_streams', 'v:0', '-show_entries',
             'stream=codec_name,profile,width,height', '-of', 'csv=p=0', mp4])
    stream = r.stdout.decode().strip()
    r = run(['ffprobe', '-v', 'error', '-select_streams', 'v:0', '-show_entries',
             'packet=pts,size,flags', '-of', 'csv=p=0', mp4])
    packets = []
    for line in r.stdout.decode().splitlines():
        w = line.split(',')
        if len(w) >= 3:
            packets.append((int(w[0]), int(w[1]), w[2].startswith('K')))
    return stream, packets


def psnr(a, b):
    error = sum((p - q) * (p - q) for p, q in zip(a, b))
    return 99.0 if error == 0 else 10 * math.log10(65025.0 * len(a) / error)


def planes(frame, width, height):
    """A frame of YUYV as the encoder takes it: the luma, and the two colour
    planes, each sample the mean of two lines (h264e.c, load_mb)."""
    line = width * 2
    u, v = bytearray(), bytearray()
    for row in range(0, height, 2):
        upper = frame[row * line:(row + 1) * line]
        lower = frame[(row + 1) * line:(row + 2) * line]
        u += bytes((a + b + 1) >> 1 for a, b in zip(upper[1::4], lower[1::4]))
        v += bytes((a + b + 1) >> 1 for a, b in zip(upper[3::4], lower[3::4]))
    return frame[0::2], bytes(u) + bytes(v)


def h264e_bytes(width, height, reference):
    """H264E_BYTES of h264e.h."""
    cols, rows = (width + 15) // 16, (height + 15) // 16
    return 2304 + cols * 12 + (width * rows * 16 * 3 // 2 if reference else width * 2 + cols * rows * 16)


def picture_buffer(width, height):
    """The buffer for a compressed picture if the caller names none (video_pipeline.h)."""
    smallest = 64 + ((width + 15) // 16) * ((height + 15) // 16) * 3
    return max(min(width * height // 3, 48000), smallest + 1024)


# ---- One case -------------------------------------------------------------

class Result:
    pass


def case(binary, work, name, width, height, options, source=None, hardware=False):
    """Run the pipeline and check its file against everything that needs
    no knowledge of the case. What a case expects beyond that is added
    with expect()."""
    res = Result()
    res.name, res.options, res.problems = name, options, []
    res.width, res.height = width, height
    res.mp4 = os.path.join(work, name + '.mp4')
    res.frames = os.path.join(work, name + '_frames.yuyv')
    shown = os.path.join(work, name + '_shown.yuv')
    decoded = os.path.join(work, name + '_decoded.yuv')
    res.units, res.stats, res.keys, res.total = [], {}, [], 0
    res.memory = res.init = 0
    res.reference = res.deblock = None
    res.luma_db = res.colour_db = 0.0
    res.same = res.hardware = False
    res.coded = 'codec=0' not in options

    cmd = [binary, res.mp4, res.frames, shown, str(width), str(height)] + options
    if source is not None:
        cmd.append('from=' + source)
    r = run(cmd)
    for line in r.stdout.decode().splitlines():
        w = line.split()
        if w[0] == 'picture':
            res.units.append((w[2] == 'key', int(w[4]), int(w[6])))
        elif w[0] == 'stats':
            res.stats = {w[i]: int(w[i + 1]) for i in range(1, len(w), 2)}
        elif w[0] == 'memory':
            res.memory = int(w[1])
        elif w[0] == 'init':
            res.init = int(w[1])
        elif w[0] == 'encoder':
            res.reference, res.deblock = w[2] == '1', w[4] == '1'
    if r.returncode != 0:
        res.problems.append('the pipeline failed: ' + (r.stderr.decode(errors='replace').strip() or
                                                       r.stdout.decode(errors='replace').strip() or
                                                       str(r.returncode)))
        return res
    count = len(res.units)
    res.keys = [n for n, unit in enumerate(res.units) if unit[0]]
    res.total = sum(unit[1] for unit in res.units)

    # The file, as a player sees it.
    status, complaints = decode(res.mp4, decoded)
    if status != 0 or complaints:
        res.problems.append('ffmpeg: ' + (complaints[0] if complaints else 'status %d' % status))
        return res
    stream, packets = probe(res.mp4)
    if stream != 'h264,Constrained Baseline,%d,%d' % (width, height):
        res.problems.append('ffprobe calls the stream "%s"' % stream)
    if len(packets) != count or res.stats.get('pictures') != count:
        res.problems.append('the file holds %d pictures, the sink got %d, the pipeline counted %s'
                            % (len(packets), count, res.stats.get('pictures')))
        return res
    if [p[2] for p in packets] != [u[0] for u in res.units]:
        res.problems.append('ffprobe finds the key pictures at %s, the pipeline said %s'
                            % ([n for n, p in enumerate(packets) if p[2]], res.keys))
    if [p[1] for p in packets] != [u[1] for u in res.units]:
        res.problems.append('the pictures in the file do not have the sizes the sink was told')
    res.times = [p[0] for p in packets]
    if any(b <= a for a, b in zip(res.times, res.times[1:])) or res.times[0] != 0:
        res.problems.append('the times do not start at 0 and rise: %s ...' % res.times[:8])
    if os.path.getsize(res.mp4) != res.init + sum(unit[2] for unit in res.units):
        res.problems.append('the file is not the init segment and the units, one after another')

    # The pictures.
    frame, luma = width * height * 2, width * height
    picture = luma * 3 // 2
    src = open(res.frames, 'rb').read()
    dec = open(decoded, 'rb').read()
    res.decoded = dec
    if len(dec) != count * picture or len(src) != count * frame:
        res.problems.append('the decoder made %d pictures of %d (%d frames went in)'
                            % (len(dec) // picture, count, len(src) // frame))
        return res
    res.each_db = []
    lowest_colour = 99.0
    for n in range(count):
        y, c = planes(src[n * frame:(n + 1) * frame], width, height)
        res.each_db.append(psnr(y, dec[n * picture:n * picture + luma]))
        lowest_colour = min(lowest_colour, psnr(c, dec[n * picture + luma:(n + 1) * picture]))
    res.luma_db, res.colour_db = min(res.each_db), lowest_colour

    if not res.coded:
        # Nothing is compressed: the same bytes as the frames.
        want = b''.join(frame_server.expected_picture(src[n * frame:(n + 1) * frame], width, height)
                        for n in range(count))
        res.same = dec == want
        if not res.same:
            first = next(i for i in range(len(dec)) if dec[i] != want[i])
            res.problems.append('picture %d is not the frame it was made of, first at byte %d of it'
                                % (first // picture, first % picture))
    elif res.reference:
        # H.264 fixes the decoder to the last bit: it must show what the encoder kept.
        want = open(shown, 'rb').read()
        res.same = dec == want
        if not res.same:
            first = next((i for i in range(min(len(dec), len(want))) if dec[i] != want[i]), 0)
            res.problems.append('picture %d differs from what the encoder expects, first at byte %d of it'
                                % (first // picture, first % picture))
    if res.coded:
        mbs = (width // 16) * ((height + 15) // 16)
        if res.stats['parts_sent'] + res.stats['parts_skipped'] != count * mbs or res.stats['codec'] != 1:
            res.problems.append('parts_sent and parts_skipped do not add up to %d pictures of %d macroblocks'
                                % (count, mbs))
        if res.reference is None or res.deblock == res.reference:
            res.problems.append('the encoder was not set up as video_pipeline.h says')
        elif 'buffer=' not in ' '.join(options):
            # What the pipeline takes: three blocks whose sizes video_pipeline.h gives, and its own state.
            blocks = 16 * width * 2 + h264e_bytes(width, height, res.reference) + \
                FRAGMENT_HEAD + picture_buffer(width, height)
            if not 0 < res.memory - blocks < 1500:
                res.problems.append('the pipeline took %d bytes, %d were calculated for its three blocks'
                                    % (res.memory, blocks))

    if hardware and not res.problems:
        hw = os.path.join(work, name + '_hardware.yuv')
        status, complaints = decode(res.mp4, hw, hardware=True)
        got = open(hw, 'rb').read() if os.path.exists(hw) else b''
        res.hardware = status == 0 and not complaints and got == dec
        if not res.hardware:
            res.problems.append('the hardware decoder shows other pictures than ffmpeg' if status == 0 and not complaints
                                else 'the hardware decoder: ' + (complaints[0] if complaints else 'failed'))
    return res


def expect(res, what, ok):
    if not ok:
        res.problems.append(what)


def close_enough(res, pictures=None):
    """Every picture (or those named) is close to the frame it was made of."""
    if res.problems:
        return
    each = res.each_db if pictures is None else [res.each_db[n] for n in pictures]
    expect(res, 'a picture is only %.1f dB close to its frame in brightness' % min(each), min(each) >= PSNR_MIN)
    if pictures is None:
        expect(res, 'a picture is only %.1f dB close to its frame in colour' % res.colour_db,
               res.colour_db >= PSNR_MIN)


def joins_late(res, work, at):
    """A viewer who comes late gets the init segment and then the units from
    a key picture on (video_sink.h). That must decode, to the same pictures."""
    if res.problems:
        return
    data = open(res.mp4, 'rb').read()
    start = res.init + sum(unit[2] for unit in res.units[:at])
    late = os.path.join(work, res.name + '_late.mp4')
    out = os.path.join(work, res.name + '_late.yuv')
    with open(late, 'wb') as f:
        f.write(data[:res.init] + data[start:])
    status, complaints = decode(late, out)
    picture = res.width * res.height * 3 // 2
    if status != 0 or complaints:
        res.problems.append('a viewer who joins at picture %d: ffmpeg: %s'
                            % (at, complaints[0] if complaints else 'status %d' % status))
    elif open(out, 'rb').read() != res.decoded[at * picture:]:
        res.problems.append('a viewer who joins at picture %d sees other pictures' % at)


def refused(binary, work, results, name, width, height, options, reason):
    """A setting the pipeline must refuse, with a reason that names it."""
    res = Result()
    res.name, res.options, res.problems = name, options, []
    r = run([binary, os.path.join(work, name + '.mp4'), os.path.join(work, name + '.yuyv'),
             os.path.join(work, name + '.yuv'), str(width), str(height)] + options)
    text = r.stdout.decode(errors='replace').strip()
    res.verdict = text
    if r.returncode != 3 or reason not in text:
        res.problems.append('expected a refusal that says "%s", got status %d: %s'
                            % (reason, r.returncode, text or r.stderr.decode(errors='replace').strip()))
    results.append(res)


def server_check(res, frames_of, codec, want):
    """What the comparison of frame_server.py --check makes of a recording.
    frames_of: the case whose frames were handed out. Returns a line for
    the report, and whether it decided as it must."""
    width, height = res.width, res.height
    frame = width * height * 2
    src = open(frames_of.frames, 'rb').read()
    sent = {n + 1: frame_server.expected_picture(src[n * frame:(n + 1) * frame], width, height)
            for n in range(len(src) // frame)}
    said = io.StringIO()
    with contextlib.redirect_stdout(said):
        ok = frame_server.compare_recording(res.mp4, sent, width, height, max(len(res.units) // 5, 1), codec)
    lines = said.getvalue().strip().splitlines()
    detail = ' '.join(line.strip() for line in lines if 'the same' in line)
    what = '%s against %s frames, codec %s' % (res.name, 'its own' if frames_of is res else frames_of.name + "'s",
                                              codec or 'not told')
    return '%-62s %s  (%s)' % (what, ('passed' if ok else 'refused') + (', as it must' if ok == want else ', WRONGLY'),
                               detail), ok == want


# ---- All cases ------------------------------------------------------------

def main():
    ap = argparse.ArgumentParser(description='Check the video pipeline with the encoder of components/h264e, '
                                             'on this computer, against ffmpeg.')
    ap.add_argument('--keep', metavar='DIR', help='keep the files there')
    args = ap.parse_args()
    for tool in ('ffmpeg', 'ffprobe'):
        if shutil.which(tool) is None:
            sys.exit('h264e_pipeline_check: %s is needed (it is what the stream is checked against)' % tool)

    work = args.keep or tempfile.mkdtemp(prefix='h264e_pipeline_check_')
    os.makedirs(work, exist_ok=True)
    checked = os.path.join(work, 'h264e_pipeline_check')
    as_on_esp32 = os.path.join(work, 'h264e_pipeline_check_unsigned')
    build(checked, ['-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined', '-fsigned-char'])
    build(as_on_esp32, ['-O2', '-funsigned-char'])

    hw = 'videotoolbox' in run(['ffmpeg', '-hide_banner', '-hwaccels']).stdout.decode()
    results, failed = [], []
    made = {}

    def pictures(kind, width, height, frames):
        key = (kind, width, height, frames)
        if key not in made:
            made[key] = os.path.join(work, '%s_%dx%d_%d.yuyv' % (kind, width, height, frames))
            lavfi(made[key], kind, width, height, frames)
        return made[key]

    def go(name, width, height, options, kind=None, binary=checked, hardware=False):
        count = next((int(o.split('=')[1]) for o in options if o.startswith('pictures=')), 60)
        source = pictures(kind, width, height, count) if kind else None
        res = case(binary, work, name, width, height, options, source, hardware and hw)
        res.source = kind or 'pattern'
        results.append(res)
        return res

    # The board's test pattern at the size the encoder's memory holds a picture of, and at one it does not.
    small = r = go('h264_160x120', 160, 120, [], hardware=True)
    expect(r, 'the encoder does not keep the last picture', r.reference is True)
    expect(r, 'key pictures at %s, not at 0 and 50' % r.keys, r.keys == [0, 50])
    expect(r, 'the pictures are not 200 ms apart', r.problems or r.times == [200 * n for n in range(60)])
    expect(r, 'little was skipped of a picture in which little moves',
           r.problems or r.stats['parts_skipped'] >= 58 * 80 * 9 // 10)
    close_enough(r)
    joins_late(r, work, 50)
    large = r = go('h264_320x240', 320, 240, [], hardware=True)
    expect(r, 'the encoder keeps the last picture, in more memory than it may take', r.reference is False)
    expect(r, 'key pictures at %s, not at 0 and 50' % r.keys, r.keys == [0, 50])
    close_enough(r)
    joins_late(r, work, 50)
    # The plain codec as a control: the same pipeline, sink and file around it.
    plain = r = go('plain_160x120', 160, 120, ['codec=0'])
    expect(r, 'key pictures at %s, not at 0 and 50' % r.keys, r.keys == [0, 50])
    expect(r, 'the compressed stream is not a tenth of the plain one', r.total > 10 * small.total)
    r = go('plain_all_keys', 160, 120, ['codec=0', 'skip=0', 'pictures=8'])
    expect(r, 'not every picture is a key picture', r.keys == list(range(8)))

    # What happens around the pictures: a viewer comes, a frame fails, nobody watches.
    r = go('h264_events', 160, 120, ['ask=17', 'fail=30', 'idle=40'])
    expect(r, 'key pictures at %s, not at 0, 17 (asked for), 31 (after the failed frame) and 40 (a viewer came)'
           % r.keys, r.keys == [0, 17, 31, 40])
    expect(r, 'the failed frame was not counted', r.problems or r.stats['source_failures'] == 1)
    close_enough(r)
    joins_late(r, work, 17)
    joins_late(r, work, 31)
    r = go('h264_events_320', 320, 240, ['ask=17', 'fail=30', 'idle=40'])
    expect(r, 'key pictures at %s, not at 0, 17, 31 and 40' % r.keys, r.keys == [0, 17, 31, 40])
    expect(r, 'the failed frame was not counted', r.problems or r.stats['source_failures'] == 1)
    close_enough(r)
    joins_late(r, work, 31)
    r = go('h264_key_interval', 160, 120, ['key=8', 'pictures=30'])
    expect(r, 'key pictures at %s, not every 8th' % r.keys, r.keys == [0, 8, 16, 24])
    close_enough(r)
    # Every picture a key picture: the encoder then needs no last picture, and the loop filter is on.
    r = go('h264_all_keys', 160, 120, ['skip=0', 'pictures=20'])
    expect(r, 'not every picture is a key picture', r.keys == list(range(20)))
    expect(r, 'the encoder keeps a last picture that nothing builds on', r.reference is False)
    close_enough(r)

    # Pictures in which everything moves, and a camera's noise.
    moving = r = go('h264_moving', 160, 120, ['pictures=40'], kind='testsrc2', hardware=True)
    expect(r, 'the encoder does not keep the last picture', r.reference is True)
    expect(r, 'macroblocks were squeezed although the buffer has room', r.problems or r.stats['parts_held'] == 0)
    close_enough(r)
    r = go('h264_moving_320', 320, 240, ['pictures=20'], kind='testsrc2')
    expect(r, 'macroblocks were squeezed although the buffer has room', r.problems or r.stats['parts_held'] == 0)
    close_enough(r)
    r = go('h264_zoom', 160, 120, ['pictures=40', 'key=15'], kind='mandelbrot')
    close_enough(r)
    joins_late(r, work, 30)
    still = r = go('h264_testsrc', 160, 120, ['pictures=40'], kind='testsrc')
    close_enough(r)
    r = go('h264_640x480', 640, 480, ['pictures=6'], kind='testsrc2')
    expect(r, 'the encoder keeps the last picture, in more memory than it may take', r.reference is False)
    close_enough(r)
    r = go('h264_176x144', 176, 144, ['pictures=12', 'fps=10'], kind='testsrc2')
    expect(r, 'the encoder does not keep the last picture', r.reference is True)
    expect(r, 'the pictures are not 100 ms apart', r.problems or r.times == [100 * n for n in range(12)])
    close_enough(r)
    noisy = r = go('h264_noisy', 160, 120, ['noise=2'])
    expect(r, 'noise of 2 was sent as change',
           r.problems or r.stats['parts_sent'] < small.stats['parts_sent'] * 3 // 2)
    close_enough(r)

    # Less memory than the last picture needs: the threshold decides what changed.
    r = go('h264_no_last_picture', 160, 120, ['memory=20000', 'threshold=3', 'noise=2'])
    expect(r, 'the encoder keeps the last picture, in more memory than it may take', r.reference is False)
    expect(r, 'with a threshold of 3, noise of 2 was sent as change',
           r.problems or r.stats['parts_sent'] < small.stats['parts_sent'] * 3 // 2)
    close_enough(r)
    r = go('h264_no_threshold', 160, 120, ['memory=20000', 'noise=2', 'pictures=20'])
    expect(r, 'without a threshold, noise must count as change',
           r.problems or r.stats['parts_skipped'] == 0)
    close_enough(r)

    # The quantiser: as given, and rising to meet a size. Coarse pictures are valid, not close.
    r = go('h264_qp40', 160, 120, ['qp=40', 'pictures=40'], kind='testsrc2')
    expect(r, 'the pictures were not quantised with 40', r.problems or r.stats['last_qp'] == 40)
    expect(r, 'a coarser quantiser did not make the stream smaller', r.total * 2 < moving.total)
    r = go('h264_rate', 160, 120, ['bytes=1000', 'pictures=40'], kind='testsrc2')
    late = [unit[1] for unit in r.units[20:]]
    expect(r, 'the pictures stay over the size aimed for: %s' % late, sum(late) < 2 * 1000 * max(len(late), 1))
    expect(r, 'the quantiser did not rise', r.problems or 26 < r.stats['last_qp'] <= 44)

    # A buffer too small for the pictures: they must fit all the same, and stay valid.
    for name, options, kind in (('h264_small_buffer', ['buffer=1500', 'pictures=40'], 'testsrc2'),
                                ('h264_small_buffer_320', ['buffer=3000', 'pictures=20'], 'testsrc2'),
                                ('h264_smallest_buffer', ['buffer=1', 'pictures=30'], None)):
        width, height = (320, 240) if name.endswith('320') else (160, 120)
        r = go(name, width, height, options, kind=kind)
        limit = max(int(options[0].split('=')[1]), 64 + (width // 16) * ((height + 15) // 16) * 3 + 4)
        expect(r, 'a picture is larger than its buffer of %d' % limit, all(u[1] <= limit for u in r.units))
        expect(r, 'nothing was squeezed', r.problems or r.stats['parts_held'] > 0)
    # The pattern's key picture does not fit the smallest buffer; the pictures after it mend it.
    close_enough(r, range(10, 30))

    # Plain `char` as on the ESP32: the same file must come out.
    for res, kind in ((small, None), (large, None), (moving, 'testsrc2')):
        twin = go(res.name + '_unsigned', res.width, res.height, res.options, kind=kind, binary=as_on_esp32)
        expect(twin, 'the file differs between signed and unsigned char',
               open(twin.mp4, 'rb').read() == open(res.mp4, 'rb').read())

    # Settings that cannot work are refused, in words.
    refused(checked, work, results, 'refused_memory', 160, 120, ['memory=1000'], 'encoder_memory')
    refused(checked, work, results, 'refused_qp', 160, 120, ['qp=5'], 'qp')
    refused(checked, work, results, 'refused_codec', 160, 120, ['codec=2'], 'codec')
    refused(checked, work, results, 'refused_width', 168, 120, [], 'multiple of 16')
    refused(checked, work, results, 'refused_width_plain', 168, 120, ['codec=0'], 'multiple of 16')

    # ---- Report ----
    print('%-25s %-9s %-34s %4s %4s %8s %7s %6s %6s  %s'
          % ('case', 'frames', 'settings', 'pict', 'keys', 'bytes', 'memory', 'dB', 'colour', 'result'))
    for res in results:
        if hasattr(res, 'verdict'):
            verdict = 'refused: ' + res.verdict.replace('refused ', '')
            if res.problems:
                verdict = 'FAILED: ' + '; '.join(res.problems)
                failed.append(res.name)
            print('%-25s %-9s %-34s %s' % (res.name, '', ' '.join(res.options), verdict))
            continue
        verdict = 'same pictures' if res.same else 'decoded'
        if res.coded and res.reference is not None:
            verdict += ', with the last picture' if res.reference else ', without the last picture'
        if res.hardware:
            verdict += ', hardware too'
        if res.problems:
            verdict = 'FAILED: ' + '; '.join(res.problems)
            failed.append(res.name)
        print('%-25s %-9s %-34s %4d %4d %8d %7d %6.1f %6.1f  %s'
              % (res.name, res.source, ' '.join(res.options), len(res.units), len(res.keys), res.total,
                 res.memory, res.luma_db, res.colour_db, verdict))
    print('bytes: of all pictures together. memory: what the pipeline took from malloc on this computer.')
    print('dB, colour: the picture that is least like its frame, in brightness and in colour (PSNR).')

    # ---- The comparison of frame_server.py --check ----
    print('frame_server.py --check, its comparison, on these recordings:')
    for res, frames_of, codec, want in ((plain, plain, None, True), (plain, plain, 'plain', True),
                                        (still, still, None, True), (still, still, 'h264', True),
                                        (moving, moving, None, True), (moving, moving, 'h264', True),
                                        (noisy, noisy, 'h264', True), (large, large, None, True),
                                        (moving, still, None, False), (moving, still, 'h264', False),
                                        (still, moving, 'h264', False), (still, still, 'plain', False),
                                        (plain, noisy, 'plain', False)):
        if res.problems or frames_of.problems:
            continue
        line, as_it_must = server_check(res, frames_of, codec, want)
        print('  ' + line)
        if not as_it_must:
            failed.append('frame_server.py: ' + line.split('  ')[0].strip())

    if not args.keep:
        shutil.rmtree(work, ignore_errors=True)
    print('h264e_pipeline_check: %d cases, %s' % (len(results), 'all held' if not failed
                                                  else 'FAILED: ' + ', '.join(failed)))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
