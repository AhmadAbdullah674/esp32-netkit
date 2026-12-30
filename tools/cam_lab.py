#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""Measure the camera's pictures while camera_streamer runs, and change the
sensor's settings between pictures, without a flash or a restart.

The board must run camera_streamer with video.src camera-raw (YUYV), and
this computer must reach it. Python's own library is all it needs.

  cam_lab.py HOST status                  the limits and what the sensor arrived at
  cam_lab.py HOST set slow=4 ae=-1        change limits (slow, ae, gain, wb, warm, mains,
                                          tnr, expo, linehz)
  cam_lab.py HOST reg BANK REG [VALUE]    read or write a sensor register, in hex
                                          (bank 0 DSP, 1 sensor; needs the setting cam.lab 1)
  cam_lab.py HOST dump BANK FIRST COUNT   read registers in a row
  cam_lab.py HOST shot [-n 8] [-o DIR] [-t TAG]
                                          fetch pictures of a still scene, print what
                                          they measure, write DIR/TAG.png and add a
                                          line to DIR/lab.jsonl
  cam_lab.py HOST watch                   one line per picture until Ctrl+C
  cam_lab.py HOST regs [-o DIR] [-t TAG]  log the registers that every undo needs, and
                                          with -o add them as a line to DIR/regs.jsonl
  cam_lab.py HOST linerate [SECONDS]      count the sensor's pictures for SECONDS (1 to
                                          10, 10 if left out) and print the lines it
                                          reads in a second, with the command that
                                          stores the figure. No pictures meanwhile
  cam_lab.py HOST flicker                 after `set mains=60`: is the exposure a whole
                                          number of flickers of the lamps? Prints the
                                          exposure in lines and in flickers, and band_y
  cam_lab.py HOST tnr [-n 30]             the temporal noise filter off and on, on a
                                          still scene: noise and tinted rows of both
  cam_lab.py HOST wbwrites [-n 100]       how often the white balance gains changed
                                          from one picture to the next (a still scene
                                          should give 0 after settling)
  cam_lab.py HOST longframe [-n 100]      the experiment "do the tinted rows follow the
                                          exposure and gain, or the clock?": the full
                                          clock with a frame of 707 lines, rows_u of it,
                                          and a verdict. Needs the setting cam.lab 1
  cam_lab.py HOST bpc [-n 12]             the correction of dark pixels (bit 7 of DSP
                                          register 0x87) off and on: an experiment
                                          whose effect is not known. Needs cam.lab 1

HOST is the board's address with its port, for example 192.168.x.x:8080.

What `shot` measures, on N pictures of a scene that does not move:

  y_mean, y_p50, y_p99   brightness: mean, median and the 99th percentile
  clip_hi, clip_lo       percent of pixels at 250 or above, and at 5 or below
  wall_*                 the most common colour among the brighter half of the
                         pixels, which in a room is a white wall or ceiling:
                         its Y, U, V and as R, G, B. gr and gb are G - R and
                         G - B: 0 and 0 is a neutral white, both positive is a
                         green tint
  u_mean, v_mean         mean colour of the whole picture (128 is none)
  noise_y, noise_u, noise_v
                         how much one pixel changes from picture to picture
                         (standard deviation, mean over pixels that are not
                         clipped)
  rows_u, rows_v         rows a picture whose mean U or V is 3 or more away
                         from the same row's median over the pictures: the
                         tinted lines
  band_y                 slow changes of brightness down the picture between
                         pictures (rms over 9 rows): the bands of a lamp
                         that flickers
  moving                 percent of pixels that changed by more than 30: above
                         a few percent the scene moved and the noise figures
                         mean nothing
  ms                     median time to fetch one picture
  gain, exposure, luma   what the sensor reported with the pictures

`longframe` and `bpc` write registers and undo that when they end, also after
an error or Ctrl+C. No command here writes register 0x11 of the sensor (its
clock): the value 0x07 there stops the sensor from taking register writes.
`set slow=N` changes the clock.
"""
import json
import os
import statistics as st
import struct
import sys
import time
import urllib.error
import urllib.request
import zlib


def _refusal(e):
    """The text the board sent with an HTTP error, or the error's own name."""
    text = e.read().decode('ascii', 'replace').strip()
    return text or 'HTTP %d %s' % (e.code, e.reason)


class Frame:
    def __init__(self, data, width, height, sensor, ms):
        self.data, self.w, self.h, self.sensor, self.ms = data, width, height, sensor, ms


class Lab:
    def __init__(self, host, timeout=8.0):
        self.base = 'http://' + host
        self.timeout = timeout
        stats = self._pairs(self.get('/stats')[0].decode('ascii', 'replace'))
        self.w, self.h = int(stats.get('width', 0)), int(stats.get('height', 0))
        self.source = stats.get('source', '')

    def get(self, path, timeout=None):
        """Fetch a path. timeout: seconds to wait, the Lab's own if left out."""
        with urllib.request.urlopen(self.base + path, timeout=timeout or self.timeout) as r:
            return r.read(), r.headers

    def _cam(self, query='', timeout=None):
        """One answer of /cam as numbers. The text of a refusal becomes the error."""
        try:
            d = self._pairs(self.get('/cam' + ('?' + query if query else ''), timeout)[0].decode())
        except urllib.error.HTTPError as e:
            raise RuntimeError(_refusal(e))
        return {k: (int(v) if v.lstrip('-').isdigit() else v) for k, v in d.items()}

    @staticmethod
    def _pairs(text, sep='\n'):
        out = {}
        for part in text.strip().split(sep):
            if '=' in part:
                k, v = part.split('=', 1)
                out[k.strip()] = v.strip()
        return out

    def status(self):
        """The limits and the sensor's state, as numbers."""
        return self._cam()

    def tune(self, **limits):
        """Change limits: slow, ae, gain, wb, warm, mains, tnr, expo, linehz.
        Returns the new status."""
        return self._cam('&'.join('%s=%d' % kv for kv in limits.items()))

    def reset(self):
        """Set the sensor up again: every register back to the app's values."""
        return self._cam('reset=1')

    def count_lines(self, seconds):
        """Let the board count the sensor's pictures for `seconds` (1 to 10).
        Returns the status, with measured_line_hz if the firmware knows how.
        No pictures can be fetched meanwhile."""
        return self._cam('measure=%d' % seconds, timeout=seconds + 8)

    def reg(self, bank, reg, value=None, count=1):
        """Read `count` registers from `reg`, after writing `value` to the first.
        A write to register 0x11 of the sensor (bank 1), its clock, is refused:
        the value 0x07 there stops the sensor from taking register writes."""
        if value is not None and bank == 1 and reg == 0x11:
            raise RuntimeError('Refused: register 0x11 of the sensor is its clock, and a wrong value there '
                               'stops the sensor from taking register writes. Use `set slow=N` for the clock.')
        if value is not None and reg == 0xFF:
            raise RuntimeError('Refused: register 0xFF selects the bank, which is the first argument here. '
                               'Written by hand it would send the next write to the other bank.')
        path = '/reg?b=%d&r=%x&n=%d' % (bank, reg, count)
        if value is not None:
            path += '&v=%x' % value
        try:
            return [int(x, 16) for x in self.get(path)[0].decode().split()]
        except urllib.error.HTTPError as e:
            raise RuntimeError(_refusal(e))

    def frame(self):
        t0 = time.time()
        data, headers = self.get('/frame.yuv')
        ms = (time.time() - t0) * 1000
        if len(data) != self.w * self.h * 2:
            raise RuntimeError('a picture of %d bytes, not %d x %d YUYV' % (len(data), self.w, self.h))
        sensor = {k: int(v) for k, v in self._pairs(headers.get('X-Cam', ''), ' ').items()}
        return Frame(data, self.w, self.h, sensor, ms)

    def frames(self, n):
        return [self.frame() for _ in range(n)]

    def settle(self, max_s=8.0, quiet_s=0.7):
        """Wait until gain, exposure and brightness stand still. Returns the
        seconds it took, or None if they still moved after max_s."""
        t0 = time.time()
        last, since = None, time.time()
        while time.time() - t0 < max_s:
            s = self.status()
            now = (s.get('gain_x16'), s.get('exposure'), s.get('luma', 0) // 3)
            if now != last:
                last, since = now, time.time()
            elif time.time() - since >= quiet_s:
                return since - t0
            time.sleep(0.1)
        return None


# ---- Measuring ------------------------------------------------------------

def _rows(fr, off, step):
    w2 = fr.w * 2
    return [sum(fr.data[r * w2 + off:(r + 1) * w2:step]) / (w2 // step) for r in range(fr.h)]


def wall(fr):
    """The most common colour among the brighter half of the pixels."""
    d = fr.data
    ys = [(d[i] + d[i + 2]) // 2 for i in range(0, len(d), 4)]
    us, vs = d[1::4], d[3::4]
    lo = sorted(ys)[len(ys) // 2]
    hist = {}
    for y, u, v in zip(ys, us, vs):
        if lo <= y < 240:
            key = (u // 2, v // 2)
            hist[key] = hist.get(key, 0) + 1
    if not hist:
        return None
    (bu, bv), _ = max(hist.items(), key=lambda kv: kv[1])
    sy = su = sv = n = 0
    for y, u, v in zip(ys, us, vs):
        if lo <= y < 240 and abs(u // 2 - bu) <= 2 and abs(v // 2 - bv) <= 2:
            sy += y; su += u; sv += v; n += 1
    y, u, v = sy / n, su / n, sv / n
    r, g, b = yuv_rgb(y, u, v)
    return {'wall_y': y, 'wall_u': u, 'wall_v': v, 'wall_r': r, 'wall_g': g, 'wall_b': b,
            'gr': g - r, 'gb': g - b, 'wall_share': 100.0 * n / len(ys)}


def yuv_rgb(y, u, v):
    return (y + 1.402 * (v - 128), y - 0.344136 * (u - 128) - 0.714136 * (v - 128), y + 1.772 * (u - 128))


def _noise(planes):
    """Mean over pixels of the standard deviation over the pictures."""
    n = len(planes)
    total = cnt = 0
    for vals in zip(*planes):
        m = sum(vals) / n
        if 20 < m < 235:
            total += (sum((x - m) ** 2 for x in vals) / n) ** 0.5
            cnt += 1
    return total / cnt if cnt else 0.0


def _tinted(rows):
    """Rows a picture that are 3 or more off the row's median over the pictures."""
    h = len(rows[0])
    med = [st.median(f[r] for f in rows) for r in range(h)]
    count = 0
    for f in rows:
        d = [f[r] - med[r] for r in range(h)]
        g = st.median(d)
        count += sum(abs(x - g) >= 3 for x in d)
    return count / len(rows)


def _bands(rows):
    h = len(rows[0])
    med = [st.median(f[r] for f in rows) for r in range(h)]
    sq = cnt = 0
    for f in rows:
        d = [f[r] - med[r] for r in range(h)]
        g = st.median(d)
        d = [x - g for x in d]
        for r in range(4, h - 4):
            s = sum(d[r - 4:r + 5]) / 9
            sq += s * s; cnt += 1
    return (sq / cnt) ** 0.5 if cnt else 0.0


def measure(frames):
    """What a list of pictures of a still scene measures. See the top of the file."""
    m = {}
    f0 = frames[0]
    ys = sorted(b for fr in frames for b in fr.data[0::2])
    n = len(ys)
    m['y_mean'] = sum(ys) / n
    m['y_p50'], m['y_p99'] = ys[n // 2], ys[n * 99 // 100]
    m['clip_hi'] = 100.0 * sum(1 for y in ys[n * 9 // 10:] if y >= 250) / n
    m['clip_lo'] = 100.0 * sum(1 for y in ys[:n // 10] if y <= 5) / n
    m['u_mean'] = sum(sum(fr.data[1::4]) for fr in frames) / (n / 2)
    m['v_mean'] = sum(sum(fr.data[3::4]) for fr in frames) / (n / 2)
    walls = [w for w in (wall(fr) for fr in frames[:4]) if w]
    if walls:
        for k in walls[0]:
            m[k] = sum(w[k] for w in walls) / len(walls)
    if len(frames) >= 3:
        m['noise_y'] = _noise([fr.data[0::2] for fr in frames])
        m['noise_u'] = _noise([fr.data[1::4] for fr in frames])
        m['noise_v'] = _noise([fr.data[3::4] for fr in frames])
        ry = [_rows(fr, 0, 2) for fr in frames]
        m['rows_u'] = _tinted([_rows(fr, 1, 4) for fr in frames])
        m['rows_v'] = _tinted([_rows(fr, 3, 4) for fr in frames])
        m['band_y'] = _bands(ry)
        moved = sum(1 for vals in zip(*[fr.data[0::8] for fr in frames]) if max(vals) - min(vals) > 30)
        m['moving'] = 100.0 * moved / (len(f0.data) // 8)
    m['ms'] = st.median(fr.ms for fr in frames)
    for k in ('gain_x16', 'exposure', 'luma', 'clock_div'):
        vals = [fr.sensor[k] for fr in frames if k in fr.sensor]
        if vals:
            m[k] = st.median(vals)
    if 'gain_x16' in m:
        m['gain'] = m.pop('gain_x16') / 16.0
    return m


def line(m):
    """The measurements that matter most, in one line."""
    def g(k, fmt='%.1f'):
        return fmt % m[k] if k in m else '-'
    return ('Y %s p50 %s p99 %s clip %s%% | wall R %s G %s B %s (G-R %s, G-B %s) | noise Y %s U %s V %s '
            'rows %s band %s | gain %s exp %s | %s ms%s' % (
                g('y_mean', '%.0f'), g('y_p50', '%d'), g('y_p99', '%d'), g('clip_hi'),
                g('wall_r', '%.0f'), g('wall_g', '%.0f'), g('wall_b', '%.0f'), g('gr', '%+.0f'), g('gb', '%+.0f'),
                g('noise_y', '%.2f'), g('noise_u', '%.2f'), g('noise_v', '%.2f'), g('rows_u'), g('band_y', '%.2f'),
                g('gain', '%.2f'), g('exposure', '%d'), g('ms', '%.0f'),
                '  SCENE MOVED %.0f%%' % m['moving'] if m.get('moving', 0) > 3 else ''))


# ---- Pictures to look at --------------------------------------------------

_FONT = {
    '0': 0x7B6F, '1': 0x2C97, '2': 0x73E7, '3': 0x73CF, '4': 0x5BC9, '5': 0x79CF, '6': 0x79EF, '7': 0x7249,
    '8': 0x7BEF, '9': 0x7BCF, 'a': 0x2BED, 'b': 0x6BAE, 'c': 0x3923, 'd': 0x6B6E, 'e': 0x79A7, 'f': 0x79A4,
    'g': 0x396B, 'h': 0x5BED, 'i': 0x7497, 'j': 0x126A, 'k': 0x5BAD, 'l': 0x4927, 'm': 0x5FED, 'n': 0x6B6D,
    'o': 0x2B6A, 'p': 0x6BA4, 'q': 0x2B73, 'r': 0x6BAD, 's': 0x388E, 't': 0x7492, 'u': 0x5B6F, 'v': 0x5B6A,
    'w': 0x5BFD, 'x': 0x5AAD, 'y': 0x5A92, 'z': 0x72A7, '-': 0x01C0, '=': 0x0E38, '.': 0x0002, '+': 0x05D0,
    '/': 0x12A4, ':': 0x0410, '_': 0x0007, '%': 0x52A5, ' ': 0,
}


def rgb_rows(fr, scale=1):
    """The picture as rows of RGB bytes, each pixel `scale` times as large."""
    out = []
    w2 = fr.w * 2
    for r in range(fr.h):
        row = bytearray()
        d = fr.data[r * w2:(r + 1) * w2]
        for i in range(0, w2, 4):
            u, v = d[i + 1] - 128, d[i + 3] - 128
            dr, dg, db = (91881 * v) >> 16, (22554 * u + 46802 * v) >> 16, (116130 * u) >> 16
            for y in (d[i], d[i + 2]):
                px = bytes((max(0, min(255, y + dr)), max(0, min(255, y - dg)), max(0, min(255, y + db))))
                row += px * scale
        out.extend([bytes(row)] * scale)
    return out


def _label(text, width, scale=2):
    rows = [bytearray(width * 3) for _ in range(7 * scale)]
    x = scale
    for ch in text.lower():
        bits = _FONT.get(ch, 0x7FFF)
        if x + 4 * scale > width:
            break
        for cy in range(5):
            for cx in range(3):
                if bits >> (14 - (cy * 3 + cx)) & 1:
                    for sy in range(scale):
                        for sx in range(scale):
                            o = (x + cx * scale + sx) * 3
                            rows[(1 + cy) * scale + sy][o:o + 3] = b'\xff\xff\xff'
        x += 4 * scale
    return [bytes(r) for r in rows]


def write_png(path, rows):
    width = len(rows[0]) // 3
    raw = b''.join(b'\x00' + r for r in rows)

    def chunk(tag, data):
        c = tag + data
        return struct.pack('>I', len(data)) + c + struct.pack('>I', zlib.crc32(c) & 0xFFFFFFFF)
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, len(rows), 8, 2, 0, 0, 0)) +
                chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))


def sheet(path, items, scale=2, columns=4):
    """Write one PNG of several pictures, each under its label.
    items: a list of (label, Frame)."""
    tiles = []
    for label, fr in items:
        pic = rgb_rows(fr, scale)
        tiles.append(_label(label, fr.w * scale) + pic)
    tw, th = len(tiles[0][0]), len(tiles[0])
    gap = bytes(6)
    out = []
    for i in range(0, len(tiles), columns):
        group = tiles[i:i + columns]
        while len(group) < columns and len(tiles) > columns:
            group.append([bytes(tw)] * th)
        for y in range(th):
            out.append(gap.join(t[y] for t in group))
        out.append(bytes(len(out[-1])))
    write_png(path, out)


def shot(lab, n=8, out=None, tag='shot', note=None):
    """Fetch n pictures, measure them, and keep a PNG and a line of the record."""
    frames = lab.frames(n)
    m = measure(frames)
    m['tag'] = tag
    if note:
        m['note'] = note
    if out:
        os.makedirs(out, exist_ok=True)
        sheet(os.path.join(out, tag + '.png'), [(tag, frames[0])], scale=max(1, 480 // lab.w))
        with open(os.path.join(out, tag + '.yuv'), 'wb') as f:
            f.write(frames[0].data)
        with open(os.path.join(out, 'lab.jsonl'), 'a') as f:
            f.write(json.dumps({k: (round(v, 3) if isinstance(v, float) else v) for k, v in m.items()}) + '\n')
    return m, frames


# ---- Checks and experiments -----------------------------------------------

# The registers that every undo needs, by bank.
SENSOR_REGS = (0x00, 0x03, 0x04, 0x0C, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x2A, 0x2B, 0x2D, 0x2E,
               0x32, 0x45, 0x46, 0x47, 0x4E, 0x4F, 0x50, 0x5A)
DSP_REGS = (0x50, 0x5A, 0x86, 0x87, 0xC2, 0xC3, 0xC7, 0xCC, 0xCD, 0xCE)

NEW_LIMITS = ('mains', 'tnr', 'expo', 'linehz')     # limits that an older firmware does not have

DRIVER_LINE_HZ = 21168      # the driver's own figure for the lines in a second at the undivided clock
LINE_HZ_MIN, LINE_HZ_MAX = 14000, 27000           # what the driver takes as cam.linehz
FRAME_LINES = 336           # lines of one sensor frame without dummy lines
LONG_DUMMY = 371            # dummy lines of the experiment `longframe`: a frame of 707 lines
LONG_EXPOSURE = FRAME_LINES + LONG_DUMMY - 1


def _opt(args, flag, default, kind=str):
    """The value after `flag` in the arguments, or the default."""
    if flag not in args:
        return default
    at = args.index(flag)
    if at + 1 >= len(args):
        raise RuntimeError('%s needs a value after it.' % flag)
    try:
        return kind(args[at + 1])
    except ValueError:
        raise RuntimeError('%s needs a number after it, not "%s".' % (flag, args[at + 1]))


def need(status, *keys):
    """The values of these names in a status. An older firmware does not send
    all of them: then the error says so."""
    missing = [k for k in keys if k not in status]
    if missing:
        raise RuntimeError('The firmware on the board is too old for this command: its /cam does not answer %s. '
                           'Build and flash camera_streamer again.' % ', '.join(missing))
    return [status[k] for k in keys]


def _warn_filter(lab):
    if lab.status().get('tnr_on') == 1:
        print('Warning: the temporal noise filter runs (tnr_on=1), so the noise and row figures are measured '
              'after the filter. `set tnr=0` measures the sensor itself.')


def _settle(lab):
    took = lab.settle()
    if took is None:
        print('   Gain, exposure or brightness still moved after 8 seconds; the figures may be from in between.')
    return took


def _change(name, a, b, fmt='%.2f'):
    def g(m):
        return fmt % m[name] if name in m else '-'
    return '%s %s -> %s' % (name, g(a), g(b))


def cmd_regs(lab, args):
    """Log the registers that every undo needs."""
    out, tag = _opt(args, '-o', None), _opt(args, '-t', 'regs')
    sensor = [(r, lab.reg(1, r)[0]) for r in SENSOR_REGS]
    dsp = [(r, lab.reg(0, r)[0]) for r in DSP_REGS]
    print(' '.join('S.%02X=%02x' % rv for rv in sensor))
    print(' '.join('D.%02X=%02x' % rv for rv in dsp))
    if out:
        os.makedirs(out, exist_ok=True)
        record = {'tag': tag, 'time': time.strftime('%Y-%m-%dT%H:%M:%S'),
                  'sensor': {'%02X' % r: '%02x' % v for r, v in sensor},
                  'dsp': {'%02X' % r: '%02x' % v for r, v in dsp}}
        with open(os.path.join(out, 'regs.jsonl'), 'a') as f:
            f.write(json.dumps(record) + '\n')
    return 0


def cmd_linerate(lab, args):
    """Measure the lines the sensor reads in a second."""
    try:
        seconds = int(args[0]) if args else 10
    except ValueError:
        raise RuntimeError('SECONDS is a whole number from 1 to 10, not "%s".' % args[0])
    if not 1 <= seconds <= 10:
        raise RuntimeError('SECONDS is a whole number from 1 to 10.')
    print('Counting the sensor\'s pictures for %d second%s; no pictures can be fetched meanwhile.' % (
        seconds, '' if seconds == 1 else 's'))
    # With the frame at its own length: the result then does not depend on
    # whether the sensor really adds the lines that `mains` asks for.
    before = lab.status()
    mains, expo = before.get('mains', 0), before.get('expo', 0)
    longer = None
    try:
        if mains:
            longer = lab.count_lines(seconds).get('measured_line_hz')
            lab.tune(expo=0, mains=0)
        s = lab.count_lines(seconds)
    finally:
        if mains:
            lab.tune(mains=mains, expo=expo)
    hz, frame_lines, div = need(s, 'measured_line_hz', 'frame_lines', 'clock_div')
    if longer:
        # The board multiplies the pictures it counts by the lines it believes a frame has.
        off = 100.0 * (longer - hz) / hz
        print('With mains=%d the same count gave %d: %s' % (mains, longer, (
            'the sensor makes the frame as long as the driver asked.' if abs(off) < 2 else
            '%.1f %% off, so the sensor does NOT make the frame as long as the driver asked.' % off)))
    if hz <= 0 or frame_lines <= 0:
        raise RuntimeError('The board answered measured_line_hz=%s and frame_lines=%s, which is no measurement.'
                           % (hz, frame_lines))
    div = max(1, div)
    off = 100.0 * (hz - DRIVER_LINE_HZ) / DRIVER_LINE_HZ
    print('The sensor reads %d lines a second at its undivided clock.' % hz)
    print('The driver\'s own figure is %d: the measurement is %s.' % (
        DRIVER_LINE_HZ, 'the same' if hz == DRIVER_LINE_HZ else
        '%.2f %% %s' % (abs(off), 'higher' if off > 0 else 'lower')))
    print('At the clock in use (divided by %d) and %d lines a frame that is %.2f pictures a second.' % (
        div, frame_lines, hz / float(frame_lines) / div))
    print('One flicker of the lamps is %.1f lines at 60 Hz mains and %.1f lines at 50 Hz mains, '
          'at the clock in use.' % (hz / float(div) / 120, hz / float(div) / 100))
    if not LINE_HZ_MIN <= hz <= LINE_HZ_MAX:
        print('Do NOT store this figure: the driver takes %d to %d only, and with another value in '
              'cam.linehz it refuses all cam. settings at the start. Pictures were probably missed in '
              'the count; try again.' % (LINE_HZ_MIN, LINE_HZ_MAX))
        return 1
    print('Store it with: ./run.sh camera_streamer set cam.linehz %d' % hz)
    return 0


def flicker_verdict(s):
    """What the exposure of a status says about the lamps' flicker, in one line."""
    exposure, gain, flicker = need(s, 'exposure', 'gain_x16', 'flicker_x16')
    if flicker == 0:
        return 'mains is 0: set mains=60 (or 50) first'
    whole = int(round(exposure * 16.0 / flicker))
    if whole >= 1 and abs(exposure - whole * flicker / 16.0) <= 1:
        return 'the exposure is %d whole flicker%s' % (whole, '' if whole == 1 else 's')
    if s.get('expo') == 1 and s.get('flickers') == 0:
        return ('the driver sets the exposure (expo=1) and holds it below one flicker, because the '
                'scene is too bright for a whole one')
    if gain > 16:
        if s.get('expo') == 1:
            return ('the driver sets the exposure (expo=1), but it is not a whole number of flickers: '
                    'measure the line rate with `linerate`')
        return 'the sensor does not use the longer frame or the flicker step: try `set expo=1`'
    if whole < 1:
        return ('the exposure is shorter than one flicker and the gain is 1: the scene is too bright '
                'for an exposure of whole flickers')
    return ('the exposure is not a whole number of flickers, but the gain is 1: the scene is bright, '
            'and the sensor shortened the exposure instead of the gain')


def cmd_flicker(lab, args):
    """The check after switching `mains` on."""
    _settle(lab)
    s = lab.status()
    exposure, gain, flicker, frame_lines, mains, expo = need(
        s, 'exposure', 'gain_x16', 'flicker_x16', 'frame_lines', 'mains', 'expo')
    in_flickers = '%.2f flickers of %.1f lines' % (exposure * 16.0 / flicker, flicker / 16.0) if flicker else \
        'no flicker step'
    print('exposure %d lines = %s | frame %d lines | gain %.2f | mains %s expo %s' % (
        exposure, in_flickers, frame_lines, gain / 16.0, mains, expo))
    if flicker and exposure == FRAME_LINES - 1:
        print('The exposure is the frame\'s length without the dummy lines (%d) minus 1.' % FRAME_LINES)
    print('Verdict: %s.' % flicker_verdict(s))
    m = measure(lab.frames(8))
    print('band_y %.2f over 8 pictures (the bands of a lamp that flickers; a still scene without them '
          'is near 0).' % m['band_y'])
    return 0


def cmd_tnr(lab, args):
    """The temporal noise filter off and on, on a still scene."""
    n = max(3, _opt(args, '-n', 30, int))
    before, = need(lab.status(), 'tnr')
    try:
        need(lab.tune(tnr=0), 'tnr_on')
        _settle(lab)
        off = measure(lab.frames(n))
        print('tnr=0: ' + line(off))
        if lab.tune(tnr=1).get('tnr_on') != 1:
            print('The filter does not run at this picture size (tnr_on=0). It needs uncompressed pictures '
                  'of 160x120 or smaller, and 38400 bytes of free memory.')
            return 1
        lab.frames(10)
        on = measure(lab.frames(n))
        print('tnr=1: ' + line(on))
        print('Filter off -> on: %s | %s | %s | %s' % (
            _change('noise_y', off, on), _change('noise_u', off, on), _change('noise_v', off, on),
            _change('rows_u', off, on, '%.1f')))
        print('Expected, from a test on a computer with synthetic pictures: noise Y 1.2-1.4 -> 0.80-0.90, '
              'U and V 1.6-1.9 -> 0.76-0.86.')
    finally:
        lab.tune(tnr=before)
    return 0


def cmd_wbwrites(lab, args):
    """Count the changes of the white balance gains between pictures."""
    n = max(2, _opt(args, '-n', 100, int))
    gains = []
    for _ in range(n):
        gains.append(tuple(need(lab.frame().sensor, 'wb_r', 'wb_b')))
    changes = sum(1 for a, b in zip(gains, gains[1:]) if a != b)
    print('The white balance gains changed %d times in %d pictures. First: wb_r=%d wb_b=%d. Last: wb_r=%d wb_b=%d.'
          % ((changes, n) + gains[0] + gains[-1]))
    print('A still scene should give 0 after settling.')
    return 0


def _exposure_by_hand(lab, lines):
    """Take the exposure away from the sensor's control and set it in lines.
    The sensor keeps the gain."""
    lab.reg(1, 0x13, lab.reg(1, 0x13)[0] & 0xFE)
    lab.reg(1, 0x45, (lab.reg(1, 0x45)[0] & 0xC0) | ((lines >> 10) & 0x3F))
    lab.reg(1, 0x10, (lines >> 2) & 0xFF)
    lab.reg(1, 0x04, (lab.reg(1, 0x04)[0] & 0xFC) | (lines & 3))


def cmd_longframe(lab, args):
    """Do the tinted rows follow the exposure and gain, or the clock?"""
    n = max(3, _opt(args, '-n', 100, int))
    before = lab.status()
    restore = dict(zip(('slow', 'mains', 'tnr', 'expo'), need(before, 'slow', 'mains', 'tnr', 'expo')))
    print('Before: %s, and the sensor registers 0x46 = 0x%02x, 0x47 = 0x%02x.' % (
        ' '.join('%s=%s' % kv for kv in restore.items()), lab.reg(1, 0x46)[0], lab.reg(1, 0x47)[0]))
    try:
        print('a. The full clock with the frame as it is: slow=1 mains=0 tnr=0 expo=0.')
        lab.tune(slow=1, mains=0, tnr=0, expo=0)
        _settle(lab)
        base = measure(lab.frames(12))
        need(base, 'gain', 'exposure')
        print('   Baseline: gain %.2f, exposure %d lines, rows_u %.1f.' % (
            base['gain'], base['exposure'], base['rows_u']))

        frame = FRAME_LINES + LONG_DUMMY
        print('b. %d dummy lines (sensor registers 0x46 = 0x%02x, 0x47 = 0x%02x): the frame gets %d lines long, '
              'about %.0f a second.' % (LONG_DUMMY, LONG_DUMMY & 0xFF, LONG_DUMMY >> 8, frame,
                                        DRIVER_LINE_HZ / float(frame)))
        lab.reg(1, 0x46, LONG_DUMMY & 0xFF)
        lab.reg(1, 0x47, LONG_DUMMY >> 8)
        _settle(lab)

        exposure, = need(lab.status(), 'exposure')
        if exposure < 690:
            print('c. The exposure is %d lines: the sensor did not lengthen it by itself. Setting %d lines by hand; '
                  'the sensor keeps the gain.' % (exposure, LONG_EXPOSURE))
            _exposure_by_hand(lab, LONG_EXPOSURE)
            _settle(lab)
        else:
            print('c. The exposure is %d lines: the sensor lengthened it by itself.' % exposure)

        gain_x16, exposure = need(lab.status(), 'gain_x16', 'exposure')
        gain = gain_x16 / 16.0
        proof = gain <= 0.7 * base['gain']
        print('d. Gain %.2f now (exposure %d lines), %.2f in the baseline.' % (gain, exposure, base['gain']))
        if not proof:
            print('   The gain did not fall to about half, so the pictures below are taken with about the same '
                  'exposure and gain as the baseline, and the result proves nothing. Either the sensor did not '
                  'take the longer exposure, or the gain was already near 1 because the scene is bright: '
                  'try a darker scene.')

        m = measure(lab.frames(n))
        print('e. ' + line(m))
        rows = m['rows_u']
        if rows <= 1.5:
            verdict = ('the rows follow exposure and gain: the full clock with a long frame is as good as '
                       'half the clock')
        elif rows >= 8:
            verdict = 'the rows follow the clock: keep cam.slow 2'
        else:
            verdict = 'not clear'
        print('   Verdict from rows_u %.1f (baseline %.1f): %s.%s' % (
            rows, base['rows_u'], verdict, '' if proof else ' The gain did not fall, so this proves nothing.'))
    finally:
        print('f. Setting the sensor up again, and back to ' + ' '.join('%s=%s' % kv for kv in restore.items()) + '.')
        try:
            lab.reset()
        finally:
            lab.tune(**restore)
    return 0


def cmd_bpc(lab, args):
    """The cheap try of the correction of dark pixels."""
    n = max(3, _opt(args, '-n', 12, int))
    old = lab.reg(0, 0x87)[0]
    print('This is an experiment: what bit 7 of DSP register 0x87 does on this board is not known.')
    try:
        if old & 0x80:
            print('Bit 7 is already set (0x%02x): clearing it for the first measurement.' % old)
            lab.reg(0, 0x87, old & 0x7F)
            lab.frames(3)
        off = measure(lab.frames(n))
        print('0x87 = 0x%02x: %s' % (old & 0x7F, line(off)))
        lab.reg(0, 0x87, old | 0x80)
        lab.frames(3)
        on = measure(lab.frames(n))
        print('0x87 = 0x%02x: %s' % (old | 0x80, line(on)))
        print('Bit 7 off -> on: %s | %s | %s | %s' % (
            _change('noise_y', off, on), _change('noise_u', off, on), _change('noise_v', off, on),
            _change('rows_u', off, on, '%.1f')))
    finally:
        lab.reg(0, 0x87, old)
        print('0x87 is 0x%02x again.' % old)
    return 0


COMMANDS = {'regs': cmd_regs, 'linerate': cmd_linerate, 'flicker': cmd_flicker, 'tnr': cmd_tnr,
            'wbwrites': cmd_wbwrites, 'longframe': cmd_longframe, 'bpc': cmd_bpc}


# ---- Command line ---------------------------------------------------------

def run(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    lab = Lab(argv[1])
    cmd, args = argv[2], argv[3:]
    if cmd == 'status':
        print(' '.join('%s=%s' % kv for kv in lab.status().items()))
    elif cmd == 'set':
        new = lab.tune(**{a.split('=')[0]: int(a.split('=')[1]) for a in args})
        print(' '.join('%s=%s' % kv for kv in new.items()))
        ignored = [a.split('=')[0] for a in args if a.split('=')[0] in NEW_LIMITS and a.split('=')[0] not in new]
        if ignored:
            sys.stdout.flush()
            print('The firmware on the board is too old for %s: nothing changed there. Build and flash '
                  'camera_streamer again.' % ', '.join(ignored), file=sys.stderr)
            return 1
    elif cmd == 'reg':
        value = int(args[2], 16) if len(args) > 2 else None
        print('%02x' % lab.reg(int(args[0]), int(args[1], 16), value)[0])
    elif cmd == 'dump':
        first, count = int(args[1], 16), int(args[2])
        for at in range(first, first + count, 16):
            vals = lab.reg(int(args[0]), at, count=min(16, first + count - at))
            print('%02x: %s' % (at, ' '.join('%02x' % v for v in vals)))
    elif cmd == 'shot':
        n, out, tag = 8, None, 'shot'
        for i, a in enumerate(args):
            if a == '-n': n = int(args[i + 1])
            if a == '-o': out = args[i + 1]
            if a == '-t': tag = args[i + 1]
        _warn_filter(lab)
        m, _ = shot(lab, n, out, tag)
        print(line(m))
    elif cmd == 'watch':
        _warn_filter(lab)
        try:
            while True:
                print(line(measure([lab.frame()])))
        except KeyboardInterrupt:
            pass
    elif cmd in COMMANDS:
        return COMMANDS[cmd](lab, args)
    else:
        print(__doc__)
        return 2
    return 0


def main(argv):
    """Run one command. An error is one plain line, and the exit code 1."""
    try:
        return run(argv)
    except KeyboardInterrupt:
        print('cam_lab: stopped.', file=sys.stderr)
        return 130
    except RuntimeError as e:
        sys.stdout.flush()
        print('cam_lab: %s' % e, file=sys.stderr)
    except urllib.error.HTTPError as e:
        print('cam_lab: the board refused %s: %s' % (e.geturl(), _refusal(e)), file=sys.stderr)
    except OSError as e:
        print('cam_lab: no answer from %s: %s' % (argv[1], getattr(e, 'reason', e)), file=sys.stderr)
    return 1


if __name__ == '__main__':
    sys.exit(main(sys.argv))
