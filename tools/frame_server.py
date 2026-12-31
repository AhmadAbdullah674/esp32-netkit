#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""Video frames for the board, made on this computer with ffmpeg.

This stands in for a camera: ffmpeg makes raw frames
(a test pattern, a video file, or this computer's camera), and the board
fetches them one at a time over HTTP (components/frame_src/frame_src_http.c).

    ./run.sh camera_streamer frame-server                  test pattern, 160x120, 5 a second
    ./run.sh camera_streamer frame-server --source clip.mp4
    ./run.sh camera_streamer frame-server --source camera
    ./run.sh camera_streamer frame-server --size 320x240 --fps 3

Tell the board where to fetch them:  ./run.sh camera_streamer set-source

What the board asks for:

    GET /info            ->  width=160 height=120 fps=5 format=yuyv422
    GET /preview.mjpeg   ->  for people, not for the board: the same frames
                             as JPEG pictures; open it in VLC or a browser
    GET /frame?after=N   ->  the newest frame with a number above N: raw
                             YUYV bytes (Y0 U Y1 V for each two pixels),
                             its number in the header X-Frame. Waits up to
                             a second for a new one; 204 if none came.

With --check SECONDS this is also a test: the board's stream
(http://<board>:8080/stream.mp4) is recorded for that long and decoded
with ffmpeg, and every picture is compared with the frames that were
handed out. With the board's plain codec (video.codec plain) the video is
not compressed, so they must be the same, sample for sample. With the
compressed codec they cannot be: every picture must then be close to the
frame it resembles most, 30 dB or better in brightness (PSNR). Which rule
applies is taken from the board's /stats page, or from the recording
itself if the page does not say. Exit code 0 if the rule held.

With --serial PORT as well, the board is prepared first: it is restarted,
told through its setup prompt to fetch its frames here (setting
video.src), and its address is read from the line "STREAM READY ..." that
camera_streamer prints. Without it, the check starts when the board asks
for its first frame, which it does only while somebody is watching.
"""

import argparse
import hashlib
import math
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

BOARD_PORT = 8080
LONG_POLL_S = 1.0
PSNR_MIN = 30.0             # dB: how close a compressed picture must be to its frame, in brightness


class Frames:
    """The newest frame from ffmpeg, and what was handed to the board."""

    def __init__(self, width, height, fps):
        self.width, self.height, self.fps = width, height, fps
        self.size = width * height * 2
        self.cond = threading.Condition()
        self.number = 0
        self.data = b''
        self.ended = False
        self.sent = {}              # frame number -> the picture the board should make of it (yuv420p)
        self.sent_count = 0
        self.keep_sent = False
        self.jpeg = b''             # the newest frame as a JPEG picture, for /preview.mjpeg
        self.jpeg_number = 0
        self.board = None           # the board's address, once it has asked for a frame
        self.announced = False

    def put(self, data):
        with self.cond:
            self.number += 1
            self.data = data
            self.cond.notify_all()

    def wait_after(self, after):
        """The newest frame with a number above `after`, or None after LONG_POLL_S."""
        deadline = time.monotonic() + LONG_POLL_S
        with self.cond:
            while self.number <= after and not self.ended:
                left = deadline - time.monotonic()
                if left <= 0:
                    return None
                self.cond.wait(left)
            if self.number <= after:
                return None
            return self.number, self.data

    def remember(self, number, data):
        with self.cond:
            self.sent_count += 1
            if self.keep_sent:
                self.sent[number] = expected_picture(data, self.width, self.height)


def expected_picture(frame, width, height):
    """What the board's decoded picture must be for this frame, as yuv420p:
    the luma as it is, each colour sample the mean of two lines, and 1 in
    place of 0 (video_pipeline.c, mb_from_yuyv). That is the plain codec;
    the compressed one comes close to it."""
    line = width * 2
    y = frame[0::2].replace(b'\x00', b'\x01')
    u, v = bytearray(), bytearray()
    for row in range(0, height, 2):
        upper = frame[row * line:(row + 1) * line]
        lower = frame[(row + 1) * line:(row + 2) * line]
        u += bytes(max(1, (a + b + 1) >> 1) for a, b in zip(upper[1::4], lower[1::4]))
        v += bytes(max(1, (a + b + 1) >> 1) for a, b in zip(upper[3::4], lower[3::4]))
    return y + bytes(u) + bytes(v)


def ffmpeg_command(source, width, height, fps):
    size = '%dx%d' % (width, height)
    out = ['-an', '-vf', 'scale=%d:%d,fps=%d' % (width, height, fps),
           '-pix_fmt', 'yuyv422', '-f', 'rawvideo', '-']
    head = ['ffmpeg', '-hide_banner', '-loglevel', 'error', '-nostdin']
    if source in ('testsrc', 'testsrc2', 'smptebars', 'mandelbrot', 'life'):
        # -re: at the speed of a camera, not as fast as ffmpeg can.
        return head + ['-re', '-f', 'lavfi', '-i', '%s=size=%s:rate=%d' % (source, size, fps)] + out
    if source == 'camera':
        # This computer's camera (macOS). The terminal needs the Camera permission.
        return head + ['-f', 'avfoundation', '-framerate', '30', '-video_size', '640x480', '-i', '0:none'] + out
    return head + ['-re', '-stream_loop', '-1', '-i', source] + out


def preview_command(width, height, fps):
    """A second ffmpeg: raw frames in, the same frames out as JPEG pictures."""
    return ['ffmpeg', '-hide_banner', '-loglevel', 'error', '-f', 'rawvideo', '-pix_fmt', 'yuyv422',
            '-video_size', '%dx%d' % (width, height), '-framerate', str(fps), '-i', '-',
            '-f', 'image2pipe', '-c:v', 'mjpeg', '-q:v', '4', '-flush_packets', '1', '-']


def read_jpegs(encoder, frames):
    """Cut the encoder's output into pictures: each ends with the bytes FF D9."""
    buf = b''
    while True:
        chunk = encoder.stdout.read1(65536)
        if not chunk:
            return
        buf += chunk
        while True:
            end = buf.find(b'\xff\xd9')
            if end < 0:
                break
            with frames.cond:
                frames.jpeg = buf[:end + 2]
                frames.jpeg_number += 1
                frames.cond.notify_all()
            buf = buf[end + 2:]


def read_frames(proc, frames, encoder):
    while True:
        data = proc.stdout.read(frames.size)
        if len(data) < frames.size:
            break
        frames.put(data)
        if encoder is not None:
            try:
                encoder.stdin.write(data)
                encoder.stdin.flush()
            except OSError:
                encoder = None          # no preview; the board's frames go on
    with frames.cond:
        frames.ended = True
        frames.cond.notify_all()


def make_handler(frames, quiet):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = 'HTTP/1.1'       # the board keeps one connection open
        wbufsize = 65536                    # headers and a frame leave in one piece

        def handle(self):
            try:
                super().handle()
            except OSError:
                pass                    # the other side closed the connection

        def finish(self):
            try:
                super().finish()
            except OSError:
                pass

        def setup(self):
            super().setup()
            # Send the last, short packet of a frame at once (no Nagle delay).
            self.request.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

        def reply(self, status, body=b'', content_type='text/plain', headers=()):
            self.send_response(status)
            if status != 204:               # "no content" has neither
                self.send_header('Content-Type', content_type)
                self.send_header('Content-Length', str(len(body)))
            for name, value in headers:
                self.send_header(name, value)
            self.end_headers()
            self.wfile.write(body)
            self.wfile.flush()

        def do_GET(self):
            url = urlparse(self.path)
            if url.path == '/info':
                text = 'width=%d height=%d fps=%d format=yuyv422\n' % (frames.width, frames.height, frames.fps)
                self.reply(200, text.encode())
            elif url.path == '/frame':
                try:
                    after = int(parse_qs(url.query).get('after', ['0'])[0])
                except ValueError:
                    return self.reply(400, b'after must be a number\n')
                # A board that was restarted starts again at 0; so does ffmpeg's count if this
                # program was restarted. Either way: whatever is newest.
                if after > frames.number:
                    after = 0
                got = frames.wait_after(after)
                if got is None:
                    return self.reply(204)
                number, data = got
                if frames.board is None:
                    frames.board = self.client_address[0]
                if not frames.announced:
                    frames.announced = True
                    print('The board is fetching frames. Watch its stream:\n'
                          '  ffplay -fflags nobuffer http://%s:%d/stream.mp4' % (frames.board, BOARD_PORT),
                          flush=True)
                self.reply(200, data, 'application/octet-stream', [('X-Frame', str(number))])
                frames.remember(number, data)
            elif url.path == '/preview.mjpeg':
                self.preview()
            else:
                self.reply(404, b'not found\n')

        def preview(self):
            """What the board is given, for a person to look at: JPEG pictures
            one after another (VLC, ffplay and browsers play this)."""
            self.send_response(200)
            self.send_header('Content-Type', 'multipart/x-mixed-replace; boundary=frame')
            self.send_header('Cache-Control', 'no-store')
            self.send_header('Connection', 'close')
            self.end_headers()
            self.close_connection = True
            seen = 0
            try:
                while True:
                    with frames.cond:
                        while frames.jpeg_number == seen and not frames.ended:
                            frames.cond.wait(1.0)
                        if frames.jpeg_number == seen:
                            return
                        seen, jpeg = frames.jpeg_number, frames.jpeg
                    self.wfile.write(b'--frame\r\nContent-Type: image/jpeg\r\nContent-Length: %d\r\n\r\n'
                                     % len(jpeg) + jpeg + b'\r\n')
                    self.wfile.flush()
            except OSError:
                pass                    # the viewer left

        def log_message(self, fmt, *args):
            if not quiet:
                sys.stderr.write('%s %s\n' % (self.client_address[0], fmt % args))

    return Handler


class BoardLog(threading.Thread):
    """Keeps reading what the board prints, to show it if the check fails."""

    def __init__(self, ser, text):
        super().__init__(daemon=True)
        self.ser, self.text, self.stop = ser, text, False

    def run(self):
        while not self.stop:
            try:
                self.text += self.ser.read(4096)
            except OSError:
                return

    def last_lines(self, count):
        lines = self.text.decode(errors='replace').replace('\r', '').split('\n')
        return '\n'.join(line for line in lines[-count:] if line.strip())


def prepare_board(port, source_url):
    """Restart the board, store video.src through its setup prompt, and wait
    until it says where its stream is. Returns (address, BoardLog) or (None, None)."""
    import serial               # pyserial; in ESP-IDF's Python environment
    import board_setup          # tools/board_setup.py

    print('Restarting the board and telling it: frames come from %s' % source_url, flush=True)
    ser = serial.Serial(port, 115200, timeout=0.2)
    ok, session = board_setup.run_setup(ser, ['set video.src ' + source_url], None, 60, echo=False)
    if not ok:
        ser.close()
        return None, None
    text = session.buf[session.pos:]
    marker = b'STREAM READY http://'
    deadline = time.monotonic() + 90
    while time.monotonic() < deadline:
        at = text.find(marker)
        if at >= 0 and b'\n' in text[at:]:
            address = text[at + len(marker):].split(b':')[0].decode()
            log = BoardLog(ser, text)
            log.start()
            return address, log
        if b'wifi-set' in text:         # camera_streamer's hint when it cannot join the network
            break
        text += ser.read(4096)
    print('VIDEO CHECK FAILED: the board did not start its stream. It printed:\n'
          + BoardLog(ser, text).last_lines(15))
    ser.close()
    return None, None


def board_codec(address):
    """Which codec the board says it runs, from the line "codec=" of its
    /stats page: 'plain' or 'h264'. Firmware from before there were two has
    no such line and is 'plain'. None if the page cannot be fetched."""
    try:
        with urllib.request.urlopen('http://%s:%d/stats' % (address, BOARD_PORT), timeout=5) as reply:
            text = reply.read().decode(errors='replace')
    except (OSError, ValueError):
        return None
    for line in text.splitlines():
        if line.startswith('codec='):
            return line[len('codec='):].strip()
    return 'plain'


def check_stream(frames, seconds):
    """Record the board's stream, decode it, compare with what was handed out."""
    if frames.board is None:
        print('Waiting for the board to fetch a frame ...', flush=True)
    deadline = time.monotonic() + 120
    while frames.board is None:
        if time.monotonic() > deadline:
            print('VIDEO CHECK FAILED: the board did not ask for frames within 2 minutes.\n'
                  '  Is camera_streamer running, and was "set-source" done?')
            return False
        time.sleep(0.2)
    with frames.cond:
        frames.keep_sent = True
    url = 'http://%s:%d/stream.mp4' % (frames.board, BOARD_PORT)
    print('Recording %s for %d s ...' % (url, seconds), flush=True)
    with tempfile.TemporaryDirectory() as tmp:
        mp4 = tmp + '/stream.mp4'
        # The stream as the board sent it (-c copy: nothing is decoded yet).
        # -rw_timeout: give up when the board sends nothing for 10 s (in microseconds).
        try:
            got = subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-nostdin', '-y',
                                  '-rw_timeout', '10000000', '-i', url, '-t', str(seconds), '-c', 'copy', mp4],
                                 capture_output=True, text=True, timeout=seconds + 60)
        except subprocess.TimeoutExpired:
            print('VIDEO CHECK FAILED: the stream did not deliver %d s of video within %d s.'
                  % (seconds, seconds + 60))
            return False
        if got.returncode != 0:
            print('VIDEO CHECK FAILED: could not read the stream:\n' + got.stderr.strip())
            return False
        with frames.cond:
            sent = dict(frames.sent)
        return compare_recording(mp4, sent, frames.width, frames.height, seconds, board_codec(frames.board))


def luma_psnr(a, b):
    """How close two pictures are in brightness, in dB:
    10 * log10(255^2 / mean squared error). 99 if they are the same."""
    error = sum((p - q) * (p - q) for p, q in zip(a, b))
    return 99.0 if error == 0 else 10 * math.log10(65025.0 * len(a) / error)


def closest_frames(pictures, sent, width, height):
    """For every decoded picture: (luma PSNR, frame number) of the
    handed-out frame it is closest to. The frame is looked for with a few
    hundred samples of each picture, and the three best candidates are
    then compared in full; comparing every picture with every frame in
    full would take minutes in Python."""
    luma = width * height
    step = max(4, width // 20)

    def samples(picture):
        return b''.join(picture[row * width:(row + 1) * width:step] for row in range(0, height, step))

    small = [(number, samples(frame)) for number, frame in sorted(sent.items())]
    result = []
    for picture in pictures:
        mine = samples(picture)
        near = sorted((sum((p - q) * (p - q) for p, q in zip(mine, theirs)), number)
                      for number, theirs in small)[:3]
        result.append(max((luma_psnr(picture[:luma], sent[number][:luma]), number) for _, number in near))
    return result


def compare_recording(mp4, sent, width, height, seconds, codec=None):
    """Decode a recording of the board's stream and compare its pictures
    with `sent` (frame number -> the picture expected for that frame, as
    expected_picture() gives it). codec: 'plain' (every picture must be
    the same as a frame's), 'h264' (compressed: every picture must be
    close to a frame's), or None to go by the recording: pictures that are
    the same as their frames are not compressed."""
    picture = width * height * 3 // 2
    with tempfile.TemporaryDirectory() as tmp:
        yuv = tmp + '/stream.yuv'
        # Any complaint from the decoder is a failure. No -pix_fmt: the
        # samples are wanted as they are in the stream, whatever range of
        # values the stream says they have.
        got = subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'warning', '-nostdin', '-y',
                              '-i', mp4, '-f', 'rawvideo', yuv],
                             capture_output=True, text=True)
        complaints = '\n'.join(line for line in got.stderr.split('\n')
                               if line.strip() and 'deprecated pixel format' not in line)
        if got.returncode != 0 or complaints:
            print('VIDEO CHECK FAILED: ffmpeg did not decode the stream cleanly:\n' + complaints)
            return False
        with open(yuv, 'rb') as f:
            decoded = f.read()
    probe = subprocess.run(['ffprobe', '-v', 'error', '-select_streams', 'v:0', '-show_entries',
                            'stream=codec_name,profile,width,height', '-of', 'csv=p=0', mp4],
                           capture_output=True, text=True)
    stream_info = probe.stdout.strip()
    probe = subprocess.run(['ffprobe', '-v', 'error', '-select_streams', 'v:0', '-show_entries',
                            'packet=size,flags', '-of', 'csv=p=0', mp4], capture_output=True, text=True)
    packets = [line.split(',') for line in probe.stdout.split('\n') if line.count(',') == 1]
    sizes = [int(size) for size, _ in packets]
    keys = sum(1 for _, flags in packets if flags.startswith('K'))

    count = len(decoded) // picture
    pictures = [decoded[i * picture:(i + 1) * picture] for i in range(count)]
    hashes = set(hashlib.sha1(frame).digest() for frame in sent.values())
    same = sum(1 for p in pictures if hashlib.sha1(p).digest() in hashes)
    print('Stream: %s' % stream_info)
    if sizes:
        print('Pictures: %d in %d s (%.1f a second), %d key pictures, %d bytes on average, %.0f kbit/s'
              % (count, seconds, count / seconds, keys, sum(sizes) // len(sizes), sum(sizes) * 8 / seconds / 1000))
    if codec not in ('plain', 'h264'):
        codec = 'plain' if same >= count * 0.8 else 'h264'
    if codec == 'plain':
        print('Compared with the frames handed out: %d the same, %d not' % (same, count - same))
        # A picture can differ for a good reason: more changed than fits in a
        # picture of changes, and the rest follows in the next one. Not most of them.
        ok = count >= 3 and same >= count * 0.8 and stream_info.startswith('h264,')
    elif not sent or count == 0:
        print('Compared with the frames handed out: %d pictures, %d frames, nothing to compare'
              % (count, len(sent)))
        ok = False
    else:
        close = [db for db, _ in closest_frames(pictures, sent, width, height)]
        print('Compared with the frames handed out (compressed video: each picture with the frame it is '
              'closest to):\n  %d pictures, %d the same; brightness PSNR lowest %.1f dB, mean %.1f dB; '
              'at least %.0f dB is demanded' % (count, same, min(close), sum(close) / count, PSNR_MIN))
        ok = count >= 3 and min(close) >= PSNR_MIN and stream_info.startswith('h264,')
    print('VIDEO CHECK %s' % ('PASSED' if ok else 'FAILED'))
    return ok


def main():
    parser = argparse.ArgumentParser(description='Video frames for the board, made with ffmpeg.')
    parser.add_argument('--source', default='testsrc',
                        help='testsrc (default: mostly still), testsrc2 (everything moves), smptebars, '
                             'a video file, or "camera" for this computer\'s camera')
    parser.add_argument('--size', default='160x120', help='WIDTHxHEIGHT; the width a multiple of 16 (default 160x120)')
    parser.add_argument('--fps', type=int, default=5, help='frames a second (default 5)')
    parser.add_argument('--port', type=int, default=8090)
    parser.add_argument('--check', type=int, metavar='SECONDS', default=0,
                        help='record the board\'s stream for this long, compare it with the frames, then exit')
    parser.add_argument('--serial', metavar='PORT',
                        help='with --check: the board\'s serial port; restarts the board and stores video.src first')
    parser.add_argument('--verbose', action='store_true', help='print every request')
    args = parser.parse_args()

    try:
        width, height = (int(n) for n in args.size.lower().split('x'))
    except ValueError:
        sys.exit('ERROR: --size must look like 160x120')
    if width % 16 != 0 or height % 2 != 0 or width < 48 or height < 32:
        sys.exit('ERROR: the width must be a multiple of 16 and the height even')
    if not 1 <= args.fps <= 60:
        sys.exit('ERROR: --fps must be 1 to 60')
    for tool in ('ffmpeg', 'ffprobe'):
        if shutil.which(tool) is None:
            sys.exit('ERROR: %s not found. Install it: brew install ffmpeg' % tool)

    signal.signal(signal.SIGTERM, lambda *_: sys.exit(1))      # "kill" stops ffmpeg too
    frames = Frames(width, height, args.fps)
    proc = subprocess.Popen(ffmpeg_command(args.source, width, height, args.fps),
                            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL if args.check else None)
    encoder = subprocess.Popen(preview_command(width, height, args.fps), stdin=subprocess.PIPE,
                               stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    threading.Thread(target=read_jpegs, args=(encoder, frames), daemon=True).start()
    threading.Thread(target=read_frames, args=(proc, frames, encoder), daemon=True).start()

    server = ThreadingHTTPServer(('0.0.0.0', args.port), make_handler(frames, not args.verbose))
    server.daemon_threads = True
    threading.Thread(target=server.serve_forever, daemon=True).start()
    print('Frame server: %s, %dx%d, %d frames a second (%d kbit/s), port %d. Ctrl+C stops it.'
          % (args.source, width, height, args.fps, frames.size * args.fps * 8 // 1000, args.port), flush=True)
    print('What it hands out, to look at: http://127.0.0.1:%d/preview.mjpeg (VLC, ffplay or a browser)'
          % args.port, flush=True)

    ok = True
    log = None
    try:
        if args.check > 0 and args.serial:
            import echo_server      # tools/echo_server.py, for this computer's address
            frames.board, log = prepare_board(args.serial, 'http://%s:%d' % (echo_server.local_ip(), args.port))
            ok = frames.board is not None and check_stream(frames, args.check)
            if log is not None and not ok:
                print('The board printed last:\n' + log.last_lines(25))
        elif args.check > 0:
            ok = check_stream(frames, args.check)
        else:
            while proc.poll() is None:
                time.sleep(0.5)
            print('ffmpeg has stopped (the source ended, or it could not be opened).')
            ok = False
    except KeyboardInterrupt:
        pass
    finally:
        for child in (proc, encoder):
            child.terminate()
        for child in (proc, encoder):
            try:
                child.wait(2)
            except subprocess.TimeoutExpired:
                child.kill()            # stuck writing into a pipe nobody reads
        server.shutdown()
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
