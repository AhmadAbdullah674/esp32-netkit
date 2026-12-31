# camera_streamer

Live video from the board that a normal player can play while it is being made:

```
frames  ->  4:2:0 macroblocks  ->  H.264, compressed or not  ->  fragmented MP4  ->  HTTP
```

The ESP32 has no hardware that encodes H.264. The pipeline writes it in one of two ways, chosen with the setting `video.codec`:

- `h264`, the default: the kit's own small encoder (`components/h264e`) compresses the pictures. A key picture is predicted from itself; in the pictures between, a 16 x 16 pixel square that did not change is left out, and one that changed is sent as its difference from the last picture. **This codec was checked on a computer only:** the same C code ran there, and ffmpeg decoded its streams to the pictures the encoder expects (`tools/h264e_check.py` for the encoder, `tools/h264e_pipeline_check.py` for the pipeline around it). It has not run on a board: how many pictures a second the ESP32 reaches with it, and how much memory and stack it takes there, is not known.
- `plain`: H.264 also lets a picture be sent as plain samples ("I_PCM"), and every decoder must accept that, so the board writes a valid H.264 stream without compressing anything. Between full pictures it sends only the squares that changed, and marks the rest "skip". This is the codec that ran on the board; every figure under [Numbers](#numbers) is from it. `./run.sh camera_streamer set video.codec plain` selects it.

Frames come from the board's own test pattern, from a computer that makes them with ffmpeg and hands them out over HTTP, or from a camera (an Arducam Mini 2MP Plus). The pipeline is the same for all three. The camera can also compress its pictures to JPEG itself; the board then serves them as an MJPEG stream, without the pipeline.

## Run it

Needs Wi-Fi credentials on the board (`./run.sh camera_streamer wifi-set`, once).

```
./run.sh camera_streamer flash
./run.sh camera_streamer monitor
```

```
STREAM READY http://192.168.x.x:8080/stream.mp4
video: test pattern, 160 x 120, 5 frames a second
```

A line that names the codec follows, `video: codec h264 (compressed), video.qp not set, video.kbps not set, only what changed between key pictures` with the defaults. The output above was captured from a board before that line existed.

Watch it on a computer in the same network:

```
ffplay -fflags nobuffer http://192.168.x.x:8080/stream.mp4
```

VLC works too (Open Network). `http://192.168.x.x:8080/` is a page with the video in it, and `/stats` shows counters and memory, and for the pipeline the codec (`codec=`) and the quantiser of the last compressed picture (`qp=`). For the camera's own streams it also shows where the time of the last picture went: `wait_ms` until the sensor had made it, `read_ms` reading it from the camera, `send_ms` sending it.

## The camera

An Arducam Mini 2MP Plus, wired as in [14_camera_probe](../../examples/14_camera_probe/README.md#wiring-devkit-v1). Run that example first: it checks the wiring. The pins are the `CAM_PIN_` lines at the top of `main/main.c`.

```
./run.sh camera_streamer set-source camera          # through the pipeline: /stream.mp4
./run.sh camera_streamer set-source camera-mjpeg    # the camera's own JPEGs: /stream.mjpeg
./run.sh camera_streamer set-source camera-raw      # its pictures not compressed: /stream.yuv
```

Restart the board after either.

| | `camera` | `camera-mjpeg` | `camera-raw` |
|---|---|---|---|
| The sensor sends | uncompressed pictures (YUYV) | JPEG pictures | uncompressed pictures (YUYV) |
| The board | turns them into H.264, as for the other sources (`video.codec`) | carries the bytes from the camera to the viewer | carries the bytes from the camera to the viewer |
| Stream | `/stream.mp4` | `/stream.mjpeg` | `/stream.yuv`: one picture after another, nothing between them |
| One picture | | `/snapshot.jpg` | `/frame.yuv` |
| In a browser | `/` if the browser accepts the stream | `/` | `/` (the page turns YUYV into colours itself) |
| Size without `video.size` | 160 x 120 | 640 x 480 | 160 x 120 |
| Rate without `video.fps` | 5 a second | at most 10 a second | at most 5 a second |
| Sizes | 4:3, width divisible by 16, up to 640 x 480; only 160 x 120 was tried | 4:3, width divisible by 4, up to 1600 x 1200 | 4:3, width divisible by 4, up to 640 x 480 |

Players for the three streams:

```
ffplay -fflags nobuffer http://192.168.x.x:8080/stream.mp4
ffplay http://192.168.x.x:8080/stream.mjpeg
ffplay -fflags nobuffer -f rawvideo -pixel_format yuyv422 -video_size 160x120 -framerate 5 -vf setparams=range=full http://192.168.x.x:8080/stream.yuv
```

A raw stream says nothing about its size: `-video_size` must be the size the board runs at, or the picture is scrambled. It says nothing about its brightness range either. The camera uses the full range, 0 to 255 (Y from 1 to 255 was measured), and a player that is not told so takes it for the narrower range of television and shows the picture brighter and harsher: a wall of R 172, G 191, B 176 came out as 180, 202, 185. `-vf setparams=range=full` tells ffplay. The page at `/` converts with the full range. To keep a clip, with the time it really took: `ffmpeg -color_range pc -f rawvideo -pixel_format yuyv422 -video_size 160x120 -use_wallclock_as_timestamps 1 -i http://192.168.x.x:8080/stream.yuv -t 20 -fps_mode vfr clip.mp4`.

Uncompressed pictures are limited to 640 x 480, and the sensor sends them more slowly the larger they are (63, 31 and 8 a second at 160 x 120, 320 x 240 and 640 x 480): the camera board stores wrong bytes when they come faster ([docs/video.md](../../docs/video.md#the-arducam-mini-2mp-plus)). JPEG has no such limit.

```
STREAM READY http://192.168.x.x:8080/stream.mjpeg
video: camera, JPEG, 640 x 480, at most 10 pictures a second
```

The camera takes one picture at a time, so two viewers of the MJPEG or the raw stream get half the rate each. Exposure and gain are the sensor's own; the `cam.` settings below set their limits. For uncompressed pictures the exposure is also made to last whole flickers of 60 Hz lamps (`cam.mains`) and a filter takes out a part of the grain (`cam.tnr`); a first look at the stream on a camera showed a better picture with them, and nothing of it was measured. JPEG pictures get the same whole flickers, with the exposure set by the board (`cam.expo`), and the sensor at half its clock (`cam.slow` 2), where its noise showed less: the sensor then makes 15 a second and the stream carries every second one, 7.1 to 7.4 a second at 800 x 600 (8.5 with `cam.slow` 1). White balance is worked out by the board from the pictures (component `cam3a`), because the sensor's own takes the scene's average for grey: with two red boxes in view it showed a white wall as R 153, G 173, B 168, and the board's as R 160, G 160, B 161 in the same run. In the mode `camera-mjpeg` the board sees no pixels, so it finds the white balance on small uncompressed pictures at the start and keeps it; `/cam?calibrate=1` finds it again when the light has changed. In room light uncompressed pictures show thin horizontal lines with a blue or yellow tint, the sensor's noise, unless its clock is slowed: at 160 x 120 with Wi-Fi off, 12.8 rows a picture had the tint at `cam.slow` 1, 0.8 at 2 (the default for uncompressed pictures) and 0.1 at 4. The colour figures were measured on single pictures over the serial cable; the live streams were not measured with these settings yet.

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

To see what the computer hands out, before the board has touched it, open `http://127.0.0.1:8090/preview.mjpeg` in VLC, ffplay or a browser while the frame server runs.

Back to the board's own pattern: `./run.sh camera_streamer set-source pattern`.

The board fetches one frame per request (`GET /frame?after=N`, raw YUYV, the format the OV2640 delivers) when it is ready for the next one. A board that is too slow gets fewer frames, never old ones.

## Check it

```
./run.sh camera_streamer video-check 20
```

This runs the frame server, restarts the board and tells it to fetch its frames from this computer, records the board's stream for 20 seconds, decodes it with ffmpeg and compares every picture with the frames that were handed out. Which comparison applies is read from the line `codec=` of the board's `/stats` page:

- `plain`: nothing is compressed, so the pictures must be the same as the frames, sample for sample. The output below is from this codec.
- `h264`: a compressed picture is close to its frame, not the same. Every picture is compared with the frame it is closest to and must reach 30 dB or more in brightness (PSNR); the lowest and the mean are printed. This comparison was tried on recordings made on a computer (`tools/h264e_pipeline_check.py`), not against a board.

```
Frame server: testsrc, 160x120, 5 frames a second (1536 kbit/s), port 8090. Ctrl+C stops it.
Restarting the board and telling it: frames come from http://192.168.x.x:8090
Recording http://192.168.x.x:8080/stream.mp4 for 20 s ...
Stream: h264,Constrained Baseline,160,120
Pictures: 94 in 20 s (4.7 a second), 2 key pictures, 8514 bytes on average, 317 kbit/s
Compared with the frames handed out: 94 the same, 0 not
VIDEO CHECK PASSED
```

With the plain codec a picture may differ for one good reason: more squares changed than a picture of changes has room for, so the rest follows in the next picture (a key picture). The check passes when at least 8 of 10 pictures are the same.

The compressed codec can be checked without a board: `python3 tools/h264e_pipeline_check.py` runs the pipeline on this computer, from the board's test pattern and from ffmpeg's test pictures to `.mp4` files, and has ffmpeg decode them. It says nothing about the board's speed or memory.

Options of the frame server can follow the seconds, for example `video-check 20 --size 320x240 --fps 3` or `video-check 20 --source testsrc2`.

The tests that need no computer are in `app_tests` (`./run.sh app_tests test`, the ones named `video:`, `h264:`, `fmp4:`, `stream:`).

## Tuning the picture while it runs

With `camera-mjpeg` and `camera-raw` the sensor's limits can be read and changed over HTTP, without a restart:

```
curl 'http://192.168.x.x:8080/cam'                      # the limits, and the gain, exposure and brightness the sensor is at
curl 'http://192.168.x.x:8080/cam?slow=4&ae=-1'         # change limits: slow, ae, gain, wb (a number: 0 automatic, 5 the sensor's own, 6 hold), warm
curl 'http://192.168.x.x:8080/cam?mains=60&tnr=0'       # more limits: mains (0, 50, 60), expo (0, 1), tnr (0, 1), linehz
curl 'http://192.168.x.x:8080/cam?ahead=0'              # camera-mjpeg: do not work one picture ahead (cam.ahead)
curl 'http://192.168.x.x:8080/cam?measure=10'           # count the sensor's pictures for 10 s: measured_line_hz is the value for cam.linehz
curl 'http://192.168.x.x:8080/cam?reset=1'              # set the sensor up again
curl 'http://192.168.x.x:8080/cam?calibrate=1'          # camera-mjpeg: find the white balance again (no pictures for 3 to 5 s)
curl 'http://192.168.x.x:8080/reg?b=1&r=13'             # one register of the sensor, in hex: bank 1 (0 is the DSP), register 0x13
curl 'http://192.168.x.x:8080/reg?b=1&r=24&v=38'        # write it first; &n=16 reads 16 in a row
```

A change made this way is lost at the next restart; the `cam.` settings in the table below are what the board starts with. `/reg` answers only after `./run.sh camera_streamer set cam.lab 1`, because a wrong value can stop the sensor until the next reset. Register 0x11 of the sensor, its clock, did that with the value 0x07, so `/reg` refuses to write it (`cam.slow` sets the clock), and the bank register 0xFF as well. A single picture (`/frame.yuv`, `/snapshot.jpg`) carries the sensor's gain, exposure and brightness in the header `X-Cam`.

[tools/cam_lab.py](../../tools/cam_lab.py) uses these to measure pictures from this computer: brightness and clipped pixels, the colour of the most common bright surface (a white wall should come out with equal R, G and B), noise from picture to picture, tinted rows, and the bands of a flickering lamp. It needs `camera-raw` and Python only.

```
python3 tools/cam_lab.py 192.168.x.x:8080 status
python3 tools/cam_lab.py 192.168.x.x:8080 set slow=4
python3 tools/cam_lab.py 192.168.x.x:8080 shot -n 8 -o out -t try1     # measure 8 pictures, write out/try1.png
python3 tools/cam_lab.py 192.168.x.x:8080 linerate                     # the lines the sensor reads in a second, for cam.linehz
python3 tools/cam_lab.py 192.168.x.x:8080 flicker                      # is the exposure a whole number of flickers?
python3 tools/cam_lab.py 192.168.x.x:8080 tnr                          # noise with the filter off and on
```

The filter changes what `shot` measures: `set tnr=0` first to measure the sensor itself. `regs`, `wbwrites`, `longframe` and `bpc` are described at the top of the script; [docs/video.md](../../docs/video.md#noise-flicker-and-exposure-written-not-yet-run-on-a-camera) says in which order to use them on the first run with a camera.

One such try took 2.8 s for 8 pictures of 160 x 120, against several minutes for a change that needs a flash.

## Settings

Stored on the board with `./run.sh camera_streamer set KEY VALUE`; restart the board afterwards.

| Setting | Default | Meaning |
|---|---|---|
| `video.src` | (not set) | `pattern`, `http://<computer>:8090`, `camera`, `camera-mjpeg` or `camera-raw` |
| `video.size` | `160x120`; `640x480` for `camera-mjpeg` | size of the board's test pattern and of the camera's pictures |
| `video.fps` | `5`; `10` for `camera-mjpeg` | frames a second of the board's test pattern and of the camera |
| `cam.slow` | `2` | `1`, `2` or `4`: the sensor's clock divided once more. Longer exposure and fewer tinted lines, and the sensor makes that many times fewer pictures (63, 31 or 16 a second at 160 x 120; 31 or 15 for JPEG up to 800 x 600). For JPEG the default was `1` until 30 December 2026: at 800 x 600 in room light the pictures at `1` showed more of the sensor's noise than at `2`, with the same exposure time and gain. No effect on uncompressed pictures wider than 320, and `4` counts as `2` for those wider than 160 |
| `cam.ae` | `0` | `-2` to `2`: how bright the sensor makes the picture (mean brightness 99, 107, 117, 126 and 132 of 255 in one room) |
| `cam.gain` | `8` | the highest gain the sensor may use: `2`, `4`, `8`, `16`, `32`, `64` or `128`. Lower gives a darker picture when the light does not suffice |
| `cam.lab` | `0` | `1` allows `/reg`, which reads and writes single registers of the sensor (see "Tuning the picture while it runs") |
| `cam.wb` | `auto` | white balance. `auto`: the board works it out from the pictures (uncompressed modes; for JPEG see `cam.jpegwb`). `sensor`: the sensor's own, which tints the picture when a large coloured object is in view. `sunny`, `cloudy`, `office`, `home`: fixed. `hold`: the gains `auto` arrived at, fixed; only useful over HTTP (`/cam?wb=6`) while the board runs, for a scene of one pale colour |
| `cam.mains` | `60` | the frequency of the mains power, `50` or `60`: the exposure lasts whole flickers of the lamps, so that they leave no moving bands. With `60` the sensor's frame gets 18 lines longer at 160 x 120, so that 4 whole flickers fit (5 % fewer pictures a second from the sensor). **Set `50` where the mains has 50 Hz:** the frame then keeps its length and the sensor is told to stop at 3 flickers; if it does not (`cam_lab.py HOST flicker` says), add `cam.expo 1`. `0`: as before, the sensor finds 50 or 60 itself and the longest exposure is 3.8 flickers of a 60 Hz lamp. Seen on a camera with `60` and `cam.expo` 1 for JPEG of 800 x 600 (a frame of 707 lines); with `50` it has not run |
| `cam.expo` | `0`; `1` for `camera-mjpeg` | `1`: the board sets the exposure, in whole flickers, and the sensor only the gain. For the case that the sensor's own exposure does not reach 4 whole flickers with `cam.mains` (`cam_lab.py HOST flicker` says). Needs `cam.mains` 50 or 60. Seen on a camera for JPEG of 800 x 600 in room light: the exposure stood at 353 lines (4 flickers) and later at 706 (8 flickers) with `cam.slow` 2, and at 706 (4 flickers) with `cam.slow` 1, with the sensor's brightness reading at 45 to 49, inside its window of 44 to 50. For uncompressed pictures it has not run |
| `cam.tnr` | `1`; `0` for `camera-mjpeg` | `1`: less grain in uncompressed pictures up to 160 x 120, by mixing each picture with the one before it; things that move by a little leave a faint trail for up to four pictures. Takes 38 KB of memory. Larger pictures and JPEG are not filtered. Not yet run on a camera |
| `cam.linehz` | `0` | the lines the sensor reads in a second, as `cam_lab.py HOST linerate` measured it, for `cam.mains`. `0`: 21168, which is this board's 63 pictures a second of 336 lines |
| `cam.warm` | `0` | with `cam.wb` `auto`: `0` makes white surfaces white without any colour, `1` to `4` leave them warmer, as phones show the light of a room's lamps |
| `cam.jpegwb` | `1` | `camera-mjpeg` only: find the white balance on small uncompressed pictures before the JPEG pictures start (3 to 5 s), because in JPEG the board sees no pixels. `0`: the sensor's own white balance, as before |
| `cam.ahead` | `1` | `camera-mjpeg` only: work one picture ahead. A JPEG of up to 40 KB is read into the board's memory whole, and the sensor makes the next picture while this one is sent. At 800 x 600 with `cam.slow` 2 the stream gave 7.1 to 7.4 pictures a second with it and 4.7 to 4.8 without (pictures of 22 to 28 KB, one viewer, `video.fps` 30). Takes 40 KB of memory. `0`: every picture goes from the camera straight to the viewer, as larger JPEGs always do |
| `video.codec` | `h264` | `h264`: compressed by `components/h264e` (checked on a computer against ffmpeg, not yet run on a board). `plain`: every sample as it is, the codec all figures below were measured with |
| `video.qp` | (not set) | `h264` only: how coarsely the pictures are quantised, `10` (fine, many bits) to `51` (coarse); 6 more halve the bits, roughly. Not set or `0`: the encoder's own value, 26. A value outside 10 to 51 stops the pipeline from starting; the board prints why |
| `video.kbps` | (not set) | `h264` only: a rate to aim for, in kbit/s. The board turns it into a size for each picture (`video.kbps` * 125 / frames a second); while pictures are larger, the quantiser rises above `video.qp`, up to 44, and comes back when they are smaller. A key picture may take 4 times that size. Not set or `0`: `video.qp` always |
| `video.skip` | `1` | send only what changed between key pictures; `0`: every picture whole (with `h264`: every picture a key picture) |
| `video.threshold` | `0`; `3` for `camera` | how far a square's average may move before it counts as changed. A camera's noise moves every square a little. With `h264` it is used only where the encoder cannot keep the last picture (pictures larger than 160 x 120 with the memory it is given); where it can, the quantiser decides what is noise |

## How it is put together

| Part | Where | Knows about |
|---|---|---|
| Frame source | `components/frame_src` (`frame_src.h`) | where frames come from: test pattern, HTTP, camera |
| H.264 encoder | `components/h264e` | compresses: prediction, transform, codes; pure C, takes no memory by itself |
| H.264 writer, plain | `components/h264_ipcm` | bits only; pure C |
| MP4 writer | `components/fmp4` | boxes only; pure C |
| Pipeline | `components/video` (`video_pipeline.h`) | source in, sink out; decides key picture or changes, and gives the encoder its memory |
| Sink | `components/video` (`video_sink.h`) | the interface for "where the stream goes" |
| HTTP sink | `components/stream_http` | serves the stream to players |
| Camera | `components/arducam` (`arducam.h`) | the Arducam's two buses, picture size and format, its picture memory |
| Camera over HTTP | `main/cam_http.c` | the camera's JPEG or YUYV pictures to viewers as they are, without the pipeline |

To send the stream somewhere else, write another sink (four functions) and give it to the pipeline. The sink is told the size of every picture before its first byte, so it can send a length first.

## Numbers

Everything in this section is the plain codec (`video.codec plain`). The compressed codec has not run on a board, so there is nothing measured to put beside it. What is known of it comes from a computer and from arithmetic:

- Memory the pipeline asks for, calculated from the sizes in `video_pipeline.h`, not measured: about 46 KB at 160 x 120 (16 lines of the source 5 KB, the encoder with the last picture 33 KB, the buffer for one compressed picture 6.5 KB, 1 KB for the rest), against about 22 KB for the plain codec; about 45 KB at 320 x 240, where the encoder works without the last picture, because with it it would need 118 KB.
- Sizes of the pictures, from a computer: `python3 tools/h264e_pipeline_check.py` prints them for the board's test pattern and for ffmpeg's test pictures, with the plain codec beside them. On 30 December 2026, at 160 x 120 with the default settings: 60 pictures of the board's test pattern were 6.7 KB in all compressed and 157 KB plain; 40 pictures of `testsrc2`, in which everything moves, were 91 KB compressed (2.3 KB a picture, where the plain codec sends 31 KB for each); 40 pictures of `testsrc` were 29 KB. These are sizes of streams made on a computer, not rates of a board.

Sizes of the plain codec follow from the format:

| | 160 x 120 | 320 x 240 |
|---|---|---|
| Key picture | 31 KB | 116 KB |
| Picture in which nothing changed | 72 bytes | 147 bytes |
| Each changed square | about 386 bytes | about 386 bytes |
| Frame in from the computer (YUYV) | 38 KB | 154 KB |
| Squares that fit in a picture of changes (12 KB buffer) | 30 of 80 | 30 of 300 |

Measured on the board (DevKit V1, one viewer on the same Wi-Fi, 20 seconds each, December 2026):

| Frames from | Pictures a second | Key pictures | Average picture | Stream | Lowest free heap |
|---|---|---|---|---|---|
| the board's test pattern, 160 x 120 at 5 | 5.0 | 2 of 100 | 2.2 KB | 89 kbit/s | 158 KB |
| the computer, `testsrc` 160 x 120 at 5 (a quarter of the squares change) | 4.9 | 2 of 98 | 8.5 KB | 332 kbit/s | 155 KB |
| the computer, `testsrc2` 160 x 120 at 5 (everything changes) | 4.0 | 78 of 79 | 30.7 KB | 970 kbit/s | 149 KB |
| the computer, `testsrc` 320 x 240 at 3 | 1.8 | 34 of 35 | 113 KB | 1.6 Mbit/s | 138 KB |

With frames from the computer the Wi-Fi carries them twice, in as raw frames and out as video, so those rates are lower than a camera on the board would reach. The 320 x 240 run shows that a picture larger than the free memory goes through in strips; it is mostly key pictures there because 30 squares are a tenth of that picture.

With the camera (DevKit V1, one viewer on the same Wi-Fi, 15 seconds each, 29 December 2026, the camera pointed at a ceiling with a lamp):

| Mode | Pictures a second | Average picture | Stream | Key pictures | Lowest free heap |
|---|---|---|---|---|---|
| `camera-mjpeg`, 640 x 480, at most 10 | 9.3 | 10.5 KB | 788 kbit/s | (every JPEG is whole) | 178 KB |
| `camera`, 160 x 120 at 5 | 4.4 | 30.7 KB | 1.07 Mbit/s | 66 of 67 | 150 KB |
| `camera-raw`, 160 x 120, at most 5 | 3.9 to 4.1 | 38.4 KB | 1.2 to 1.3 Mbit/s | (every picture is whole) | 174 KB |

Through the pipeline nearly every picture was a key picture: more than 30 of the 80 squares counted as changed in each one, although the scene stood still. The threshold of 3 is too low for this sensor, or the lamp's flicker changes the brightness from picture to picture; neither has been looked into. A higher `video.threshold` is the first thing to try.

These three rows were measured before the sensor's clock for uncompressed pictures was changed (the paragraph on sizes above). The rates are set by the Wi-Fi and by `video.fps`, not by the sensor, so they should hold; they have not been measured again. With `video.fps` 10 the raw stream gave 4.8 pictures a second at 160 x 120: the limit is elsewhere and has not been found.

Free heap with the pipeline set up and nobody watching: 172 KB (175 KB with the board's own pattern). The video task had 3.6 KB of its 6 KB stack left at the lowest.
