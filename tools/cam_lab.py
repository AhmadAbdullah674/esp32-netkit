#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""Measure the camera's pictures while camera_streamer runs, and change the
sensor's settings between pictures, without a flash or a restart.

The board must run camera_streamer with video.src camera-raw (YUYV), and
this computer must reach it. Python's own library is all it needs.

  cam_lab.py HOST status                  the limits and what the sensor arrived at
  cam_lab.py HOST set slow=4 ae=-1        change limits (slow, ae, gain, wb)
  cam_lab.py HOST reg BANK REG [VALUE]    read or write a sensor register, in hex
                                          (bank 0 DSP, 1 sensor; needs the setting cam.lab 1)
  cam_lab.py HOST dump BANK FIRST COUNT   read registers in a row
  cam_lab.py HOST shot [-n 8] [-o DIR] [-t TAG]
                                          fetch pictures of a still scene, print what
                                          they measure, write DIR/TAG.png and add a
                                          line to DIR/lab.jsonl
  cam_lab.py HOST watch                   one line per picture until Ctrl+C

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

    def get(self, path):
        with urllib.request.urlopen(self.base + path, timeout=self.timeout) as r:
            return r.read(), r.headers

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
        d = self._pairs(self.get('/cam')[0].decode())
        return {k: (int(v) if v.lstrip('-').isdigit() else v) for k, v in d.items()}

    def tune(self, **limits):
        """Change limits: slow, ae, gain, wb. Returns the new status."""
        query = '&'.join('%s=%d' % kv for kv in limits.items())
        try:
            d = self._pairs(self.get('/cam?' + query)[0].decode())
        except urllib.error.HTTPError as e:
            raise RuntimeError(e.read().decode().strip())
        return {k: (int(v) if v.lstrip('-').isdigit() else v) for k, v in d.items()}

    def reset(self):
        """Set the sensor up again: every register back to the app's values."""
        d = self._pairs(self.get('/cam?reset=1')[0].decode())
        return {k: (int(v) if v.lstrip('-').isdigit() else v) for k, v in d.items()}

    def reg(self, bank, reg, value=None, count=1):
        """Read `count` registers from `reg`, after writing `value` to the first."""
        path = '/reg?b=%d&r=%x&n=%d' % (bank, reg, count)
        if value is not None:
            path += '&v=%x' % value
        try:
            return [int(x, 16) for x in self.get(path)[0].decode().split()]
        except urllib.error.HTTPError as e:
            raise RuntimeError(e.read().decode().strip())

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


# ---- Command line ---------------------------------------------------------

def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    lab = Lab(argv[1])
    cmd, args = argv[2], argv[3:]
    if cmd == 'status':
        print(' '.join('%s=%s' % kv for kv in lab.status().items()))
    elif cmd == 'set':
        print(' '.join('%s=%s' % kv for kv in lab.tune(**{a.split('=')[0]: int(a.split('=')[1]) for a in args}).items()))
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
        m, _ = shot(lab, n, out, tag)
        print(line(m))
    elif cmd == 'watch':
        try:
            while True:
                print(line(measure([lab.frame()])))
        except KeyboardInterrupt:
            pass
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
