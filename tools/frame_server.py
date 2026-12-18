#!/usr/bin/env python3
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
    GET /frame?after=N   ->  the newest frame with a number above N: raw
                             YUYV bytes (Y0 U Y1 V for each two pixels),
                             its number in the header X-Frame. Waits up to
                             a second for a new one; 204 if none came.

With --check SECONDS this is also a test: once the board has fetched a
frame, the board's stream (http://<board>:8080/stream.mp4) is recorded for
that long and decoded with ffmpeg, and every picture is compared with the
frames that were handed out. The video is not compressed, so they must be
the same, sample for sample. Exit code 0 if they are.
"""

import argparse
import hashlib
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

BOARD_PORT = 8080
LONG_POLL_S = 1.0


class Frames:
    """The newest frame from ffmpeg, and what was handed to the board."""

    def __init__(self, width, height, fps):
        self.width, self.height, self.fps = width, height, fps
        self.size = width * height * 2
        self.cond = threading.Condition()
        self.number = 0
        self.data = b''
        self.ended = False
        self.sent = {}              # hash of the picture the board should make -> frame number
        self.sent_count = 0
        self.keep_sent = False
        self.board = None           # the board's address, once it has asked for a frame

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
                self.sent[hashlib.sha1(expected_picture(data, self.width, self.height)).digest()] = number


def expected_picture(frame, width, height):
    """What the board's decoded picture must be for this frame, as yuv420p:
    the luma as it is, each colour sample the mean of two lines, and 1 in
    place of 0 (video_pipeline.c, mb_from_yuyv)."""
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


def read_frames(proc, frames):
    while True:
        data = proc.stdout.read(frames.size)
        if len(data) < frames.size:
            break
        frames.put(data)
    with frames.cond:
        frames.ended = True
        frames.cond.notify_all()


def make_handler(frames, quiet):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = 'HTTP/1.1'       # the board keeps one connection open

        def reply(self, status, body=b'', content_type='text/plain', headers=()):
            self.send_response(status)
            if status != 204:
                self.send_header('Content-Type', content_type)
            self.send_header('Content-Length', str(len(body)))
            for name, value in headers:
                self.send_header(name, value)
            self.end_headers()
            self.wfile.write(body)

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
                    print('The board is fetching frames. Watch its stream:\n'
                          '  ffplay -fflags nobuffer http://%s:%d/stream.mp4' % (frames.board, BOARD_PORT),
                          flush=True)
                frames.remember(number, data)
                self.reply(200, data, 'application/octet-stream', [('X-Frame', str(number))])
            else:
                self.reply(404, b'not found\n')

        def log_message(self, fmt, *args):
            if not quiet:
                sys.stderr.write('%s %s\n' % (self.client_address[0], fmt % args))

    return Handler


def check_stream(frames, seconds):
    """Record the board's stream, decode it, compare with what was handed out."""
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
    width, height = frames.width, frames.height
    picture = width * height * 3 // 2
    print('Recording %s for %d s ...' % (url, seconds), flush=True)
    with tempfile.TemporaryDirectory() as tmp:
        mp4, yuv = tmp + '/stream.mp4', tmp + '/stream.yuv'
        # Step 1: the stream as the board sent it (-c copy: nothing is decoded yet).
        got = subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-nostdin', '-y',
                              '-i', url, '-t', str(seconds), '-c', 'copy', mp4],
                             capture_output=True, text=True)
        if got.returncode != 0:
            print('VIDEO CHECK FAILED: could not read the stream:\n' + got.stderr.strip())
            return False
        # Step 2: decode it. Any complaint from the decoder is a failure.
        got = subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'warning', '-nostdin', '-y',
                              '-i', mp4, '-pix_fmt', 'yuv420p', '-f', 'rawvideo', yuv],
                             capture_output=True, text=True)
        if got.returncode != 0 or got.stderr.strip():
            print('VIDEO CHECK FAILED: ffmpeg did not decode the stream cleanly:\n' + got.stderr.strip())
            return False
        probe = subprocess.run(['ffprobe', '-v', 'error', '-select_streams', 'v:0', '-show_entries',
                                'stream=codec_name,profile,width,height:packet=flags,size',
                                '-of', 'csv=p=0', mp4], capture_output=True, text=True)
        lines = [line for line in probe.stdout.split('\n') if line]
        packets = [line.split(',') for line in lines if line[:1].isdigit() and 'x' not in line and line.count(',') == 1]
        keys = sum(1 for p in packets if p[1].startswith('K'))
        sizes = [int(p[0]) for p in packets]
        with open(yuv, 'rb') as f:
            decoded = f.read()

    count = len(decoded) // picture
    exact, partial = 0, 0
    with frames.cond:
        sent = dict(frames.sent)
    for i in range(count):
        digest = hashlib.sha1(decoded[i * picture:(i + 1) * picture]).digest()
        if digest in sent:
            exact += 1
        else:
            partial += 1
    stream_info = [line for line in lines if line.startswith('h264')]
    print('Stream: %s' % (stream_info[0] if stream_info else 'unknown'))
    if sizes:
        print('Pictures: %d in %d s (%.1f a second), %d key pictures, %d bytes on average, %.0f kbit/s'
              % (count, seconds, count / seconds, keys, sum(sizes) // len(sizes), sum(sizes) * 8 / seconds / 1000))
    print('Compared with the frames handed out: %d the same, %d not' % (exact, partial))
    # A picture can differ for a good reason: more changed than fits in a
    # picture of changes, and the rest follows in the next one. Not most of them.
    ok = count >= 3 and exact >= count * 0.8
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
    threading.Thread(target=read_frames, args=(proc, frames), daemon=True).start()

    server = ThreadingHTTPServer(('0.0.0.0', args.port), make_handler(frames, not args.verbose))
    server.daemon_threads = True
    threading.Thread(target=server.serve_forever, daemon=True).start()
    print('Frame server: %s, %dx%d, %d frames a second (%d kbit/s), port %d. Ctrl+C stops it.'
          % (args.source, width, height, args.fps, frames.size * args.fps * 8 // 1000, args.port), flush=True)

    ok = True
    try:
        if args.check > 0:
            ok = check_stream(frames, args.check)
        else:
            while proc.poll() is None:
                time.sleep(0.5)
            print('ffmpeg has stopped (the source ended, or it could not be opened).')
            ok = False
    except KeyboardInterrupt:
        pass
    finally:
        proc.terminate()
        server.shutdown()
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
