# camera_streamer

Live video from the board that a normal player can play while it is being made:

```
frames  ->  4:2:0 macroblocks  ->  H.264 without compression  ->  fragmented MP4  ->  HTTP
```

The ESP32 has no H.264 encoder and no room for one. H.264 also lets a picture be sent as plain samples ("I_PCM"), and every decoder must accept that, so the board writes a valid H.264 stream without compressing anything. Between full pictures it sends only the 16 x 16 pixel squares that changed, and marks the rest "skip".

There is no camera yet. Frames come from the board's own test pattern, or from a computer that makes them with ffmpeg and hands them out over HTTP. The camera will be a third source behind the same interface; nothing else changes.

## Run it

Needs Wi-Fi credentials on the board (`./run.sh camera_streamer wifi-set`, once).

```
./run.sh camera_streamer flash
./run.sh camera_streamer monitor
```

```
video: test pattern, 160 x 120, 5 frames a second
STREAM READY http://192.168.x.x:8080/stream.mp4
```

Watch it on a computer in the same network:

```
ffplay -fflags nobuffer http://192.168.x.x:8080/stream.mp4
```

VLC works too (Open Network). `http://192.168.x.x:8080/` is a page with the video in it, and `/stats` shows counters and memory.

## Frames from the computer (standing in for the camera)

```
./run.sh camera_streamer set-source        # tells the board: frames come from this computer
./run.sh camera_streamer frame-server      # ffmpeg test picture, 160x120, 5 a second
```

Other inputs:

```
./run.sh camera_streamer frame-server --source clip.mp4      # a video file, looped
./run.sh camera_streamer frame-server --source camera        # this computer's camera
./run.sh camera_streamer frame-server --source testsrc2      # a picture in which everything moves
./run.sh camera_streamer frame-server --size 320x240 --fps 3
```

Back to the board's own pattern: `./run.sh camera_streamer set-source pattern`.

The board fetches one frame per request (`GET /frame?after=N`, raw YUYV, the format the OV2640 delivers) when it is ready for the next one. A board that is too slow gets fewer frames, never old ones.

## Check it

```
./run.sh camera_streamer video-check 20
```

This runs the frame server, waits until the board fetches frames, records the board's stream for 20 seconds, decodes it with ffmpeg and compares every picture with the frames that were handed out. Nothing is compressed, so they must be the same, sample for sample.

```
Stream: h264,Constrained Baseline,160,120
Pictures: 96 in 20 s (4.8 a second), 3 key pictures, 9421 bytes on average, 361 kbit/s
Compared with the frames handed out: 96 the same, 0 not
VIDEO CHECK PASSED
```

The tests that need no computer are in `app_tests` (`./run.sh app_tests test`, the ones named `video:`, `h264:`, `fmp4:`, `stream:`).

## Settings

Stored on the board with `./run.sh camera_streamer set KEY VALUE`; restart the board afterwards.

| Setting | Default | Meaning |
|---|---|---|
| `video.src` | (not set) | `pattern`, `http://<computer>:8090`, or `camera` |
| `video.size` | `160x120` | size of the board's test pattern |
| `video.fps` | `5` | frames a second of the board's test pattern |
| `video.skip` | `1` | send only what changed between key pictures; `0`: every picture whole |
| `video.threshold` | `0` | how far a square's average may move before it counts as changed. A camera needs 2 or 3 because of its noise |

## How it is put together

| Part | Where | Knows about |
|---|---|---|
| Frame source | `components/frame_src` (`frame_src.h`) | where frames come from: test pattern, HTTP, camera (placeholder in `camera/`) |
| H.264 writer | `components/h264_ipcm` | bits only; pure C |
| MP4 writer | `components/fmp4` | boxes only; pure C |
| Pipeline | `components/video` (`video_pipeline.h`) | source in, sink out; decides key picture or changes |
| Sink | `components/video` (`video_sink.h`) | the interface for "where the stream goes" |
| HTTP sink | `components/stream_http` | serves the stream to players |

To send the stream somewhere else, write another sink (four functions) and give it to the pipeline. The sink is told the size of every picture before its first byte, so it can send a length first.

## Numbers

| | 160 x 120 | 320 x 240 |
|---|---|---|
| Key picture | 31 KB | 116 KB |
| Picture in which nothing changed | 72 bytes | 135 bytes |
| Each changed square | 386 bytes | 386 bytes |
| Frame in from the computer (YUYV) | 38 KB | 154 KB |
| Pipeline memory | about 22 KB | about 31 KB |

At 5 pictures a second, key pictures only: 1.2 Mbit/s at 160 x 120 and 4.6 Mbit/s at 320 x 240. The board's Wi-Fi manages about 2 to 3 Mbit/s, so 320 x 240 depends on most of the picture standing still.
