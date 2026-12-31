# Video: uncompressed H.264, MP4 and the camera

How `apps/camera_streamer/` makes a video stream on a chip without an encoder, and what is needed to connect a camera. To use the app, read [apps/camera_streamer/README.md](../apps/camera_streamer/README.md).

**Status:** the pipeline runs on the board with frames from a test pattern, from a computer, and from a camera: an Arducam Mini 2MP Plus, which stores each picture itself and is read over SPI ([The Arducam](#the-arducam-mini-2mp-plus)). The sections "Connecting an OV2640" and "Capture" below are a plan for a second kind of camera, a sensor on the parallel pins, and have not been tried on hardware.

## Parts

```
frame source  ->  pipeline (H.264, MP4)  ->  sink
```

- `components/frame_src` has one interface, `frame_src.h`: `open`, `begin`, `read` (16 lines of YUYV at a time), `end`, `close`. There is a test pattern made on the board, a source that fetches frames over HTTP, and the place for the OV2640 driver in `camera/`.
- `components/h264_ipcm` and `components/fmp4` are portable C without operating system calls.
- `components/video` has the pipeline (`video_pipeline.h`) and the sink interface (`video_sink.h`): `init`, `begin(key, total_len)`, `write`, `end`. A sink knows the size of every picture before its first byte.
- `components/stream_http` is a sink that serves `/stream.mp4` to up to 2 players. Pictures go from the pipeline's task straight to each connection, and nothing is queued.

To send the stream somewhere else, write another sink. The pipeline does not change.

## H.264 without compression

Espressif's `esp_h264` supports only newer chips (ESP32-S3, P4, S31), and for a long time the kit had no encoder of its own that compresses; it has one now ([H.264 with compression](#h264-with-compression)), which has not run on a board yet. This section is about the older way, which has. H.264 also lets a macroblock (16 x 16 pixels) be sent as plain samples, called I_PCM, and every decoder must accept that. The board writes a valid Baseline stream made of such macroblocks.

- **Parameter sets:** SPS with `profile_idc` 66, level 3.0, picture order count type 2, `frame_mbs_only` 1, and the size in macroblocks; PPS with CAVLC. They are sent once, in the MP4 init segment.
- **Colour:** frames arrive as YUV 4:2:2 and are sent as 4:2:0, which Baseline needs. The chroma is the mean of two lines.
- **Key pictures** are IDR pictures with one I slice for each macroblock row. A macroblock is `mb_type` I_PCM (25 in an I slice), alignment bits, then 256 Y, 64 Cb and 64 Cr bytes.
- **Pictures of changes** are P pictures in which each macroblock is I_PCM (30 in a P slice) or skipped. One slice for each row makes a skipped macroblock an exact copy: the row above is another slice, so the motion vector is always zero.
- **One slice for each row** also means that only 16 lines are held in memory, and damage to one row stays in that row.
- **Deblocking** is switched off in every slice header.
- **Fixed sizes:** `idr_pic_id` alternates between 1 and 2, which take the same number of bits, so every key picture has the same size: 30,951 bytes at 160 x 120 and 115,942 at 320 x 240 (`h264_key_picture_size()`).
- **Emulation prevention:** a sample of 0 is written as 1, so sample data never contains the byte sequence that would need an escape byte. Only the few header bytes go through that check.

### Finding what changed

The pipeline compares the sums of the four luma quarters and two chroma planes of a macroblock, plus a checksum. It keeps 16 bytes for each macroblock and no copy of the frame. `video.threshold` 0 means that any difference counts; a camera will probably need 2 or 3 because of its noise.

Changed macroblocks are collected in a 12 KB buffer, which holds 30 of them. What does not fit waits, and the next picture is a key picture. A key picture is also sent every 50 pictures and when a viewer joins.

### Bit rate

At 5 pictures a second a 320 x 240 stream of key pictures only needs about 4.6 Mbit/s, more than the 1.8 to 3.4 Mbit/s of TCP upload measured with default settings. Use 160 x 120, a lower rate, or scenes in which little changes, or tune the buffers ([networking.md](networking.md#getting-more-memory-or-speed)). Measured rates are in [measurements.md](measurements.md#video).

Some hardware decoders may not accept I_PCM. Test the player you need early.

## H.264 with compression

`components/h264e` is an encoder that compresses, written for this chip: Baseline profile, 4:2:0, CAVLC, one slice a picture, about 15 KB of code. **It has not run on an ESP32.** It was written and checked on a computer on 31 December 2026; every figure in this section is from there, and the times on the board are estimates.

- **Input** as everywhere in the kit: YUYV in strips of 16 lines, never a whole source picture.
- **Key pictures:** every macroblock is predicted from its neighbours (Intra 16x16, the best of four ways for the luma and of four for the chroma, chosen by the sum of absolute differences), the rest goes through the standard's 4 x 4 transform and quantiser and is written with its variable-length codes.
- **Other pictures, with the last picture kept** (1.5 bytes a pixel: 33 KB at 160 x 120, 118 KB at 320 x 240): a macroblock that did not change is skipped, one that changed is sent as its difference from the same place in the last picture, or as an intra one if that is closer. There is no search for motion, which suits a camera that stands still, and which lets the encoder write the new picture over the old one, so it needs one picture of memory and not two. The quantiser's dead zone takes sensor noise for "did not change": a real camera picture of 160 x 120 with noise of 2 added to every sample, 20 times in a row at `qp` 24, gave a key picture of 4.6 KB and then pictures of 8 to 107 bytes.
- **Other pictures, without it** (16 bytes a macroblock and two lines: 4 KB and 8 KB at the two sizes): a macroblock is skipped if the sums of its parts moved by less than a threshold, as in the uncompressed pipeline, and is otherwise sent as a new intra one. That costs more bits where things move, and it is what fits at 320 x 240 on a board without PSRAM. The decoder's loop filter against block edges can stay on in this mode, at no cost to the board, because the encoder never looks at the decoder's picture; with the last picture kept it is off, since the encoder would have to run the filter too.
- **A picture always fits its buffer.** The size is not known before the picture is coded, so the pipeline holds it whole before sending it. When the buffer runs short, the macroblocks that are left go in their shortest form, and with a size to aim for (`picture_bytes`) the next pictures are quantised more coarsely.
- **The parameter sets** say that the samples use the full range (0 to 255, with the matrix of ITU-R BT.601), which the uncompressed stream does not say, and that no picture is held back for reordering, so a player may show each one at once.

How it was checked, with `python3 tools/h264e_check.py`: 98 streams (ffmpeg's test sources and pictures made to reach rare codes; 16 x 16 to 640 x 480; `qp` 10 to 51; both kinds of other pictures; buffers that are too small; pictures no code can shorten) were decoded with ffmpeg 9.1. In 96 of them the decoder's pictures are, byte for byte, the pictures the encoder expects a decoder to show; the other two have the loop filter on and are as close to their source. Apple's VideoToolbox decoder gave the same bytes for the three streams it was tried on. All 665 entries of the code tables occur in streams that passed.

A second reader of the code, with a program that fed the encoder about 9,000 random set-ups and pictures, found three faults that these streams had not shown, all corrected since. The one worth knowing: from `qp` 48 on, a rare picture made the numbers of the way back from values to samples leave 16 bits, which the standard forbids, and ffmpeg then shows different samples depending on whether it counts in 16 bits or in 32 (16 samples of a 32 x 16 picture). The encoder now keeps every luma block in that range from `qp` 42 on, by taking a step off its largest value until it fits, and 18 of the 98 streams are pictures of that kind, decoded both ways. Below `qp` 42 the range cannot be left. The others were a division by zero for a size to aim for of 2^30 bytes or more, and a level number too low for pictures of unusual shape. Not tried: a decoder on another kind of processor, and the standard's own reference decoder.

The file is built for speed (`-O2`) while the rest of the kit is built for debugging (`-Og`), at which the compiler leaves the small helpers as calls for every sample; that costs 1.7 KB of flash (15.8 KB of code against 14.1 KB).

Compared with x264 at the same quantiser (Baseline profile, loop filter off, 20 pictures of 160 x 120): about as many bytes for about the same closeness to the source as its preset `ultrafast`, and up to 22 % more bytes than its preset `medium`, which is also 1 to 2 dB closer. At `qp` 26: 43.5 KB and 42.6 dB for ffmpeg's `testsrc2` (x264 `ultrafast` 40.0 KB and 41.5 dB, `medium` 35.6 KB and 43.5 dB), 27.0 KB and 38.8 dB for its `mandelbrot` (28.2 KB and 39.3 dB, 28.3 KB and 40.9 dB), 28.1 KB and 37.1 dB for eight different camera pictures (29.1 KB and 36.4 dB, 25.8 KB and 37.9 dB).

The encoder's own choices (when to try an intra macroblock in another picture, what counts as "did not change" without a look at the values, how the quantiser rounds, which lonely values are dropped) are constants at the top of `h264e.c`. They were compared on five clips of 160 x 120 at `qp` 20, 26 and 32 (the three above, the still camera picture with noise, and the same picture panning by 2 pixels a picture), by the bytes needed for the same closeness, taking 6 dB for a doubling of the bytes. Trying intra from a difference of 1 a sample, without a bias, saved 1.9 % against the first guess (5.6 % for `testsrc2`). Dropping lonely values is what keeps noise out: without it the still picture with noise took twice the bytes.

Estimated time on the ESP32, from counting the instructions an Arm processor needs for the same C code, compiled without vector instructions (40,600 for an intra macroblock of a camera picture at `qp` 24, 38,300 for a macroblock of the panning picture, 7,300 for one of a still scene with the last picture kept, 2,900 without it) and taking two clock cycles at 240 MHz for each: 0.34 ms, 0.32 ms, 0.06 ms and 0.02 ms a macroblock, so about 27 ms for a key picture of 160 x 120 and 5 ms for a picture of a still scene. This may be off by a factor of two either way.

Not done: a search for motion, Intra 4x4, the loop filter with the last picture kept, more than a simple rule for the quantiser, more than one slice ([LATER.md](../LATER.md)).

## MP4 with sizes known in advance

The stream is fragmented MP4: an init segment (`ftyp`, `moov` with the parameter sets in `avcC`), then one fragment for each picture (`moof` with `mfhd`, `traf`, `tfhd`, `tfdt`, `trun`, then `mdat`). There is one video track and no audio.

MP4 writes sizes before the data (`trun`, `mdat`), and so do many protocols a sink may use. The board has no room to hold a whole uncompressed picture and measure it, so the size must be known first. Without compression:

- a key picture has a fixed size that can be calculated;
- a picture of changes is small and is collected in the 12 KB buffer before it is sent.

Everything else streams through in strips of 16 lines. With compression (`VIDEO_CODEC_H264`, the app's setting `video.codec h264`) no size is known beforehand, and every picture, key pictures too, is coded into one buffer before it is sent; compressed pictures are small enough for that. The buffer is a third of a byte for each pixel unless set (`picture_buffer`; 6.5 KB at 160 x 120, 25.7 KB at 320 x 240, 48 KB at most), and the encoder makes every picture fit it. The encoder keeps the last picture if that fits into `encoder_memory` (48 KB unless set), which it does up to 176 x 144, and works without it above. The pipeline then takes about 46 KB at 160 x 120 and 45 KB at 320 x 240, against 22 KB without compression at 160 x 120; these are sums of what it asks for, checked by counting on a computer, not measured on the board.

Check changes to these components with ffmpeg or `ffprobe`; for the compressed stream `python3 tools/h264e_pipeline_check.py` does that for 30 cases, from the frame source to the MP4 file.

## The computer as the camera

`tools/frame_server.py` runs ffmpeg (test pictures, a video file, or the computer's camera) and serves raw YUYV frames on port 8090. The board asks for one frame at a time with `GET /frame?after=N`. The request waits for up to a second and always gives the newest frame, so a slow board gets fewer frames and never old ones.

`./run.sh camera_streamer frame-server`, `set-source` and `video-check` use it.

## The Arducam Mini 2MP Plus

An OV2640 sensor, an ArduChip and 8 MB of picture memory on one board. The ArduChip takes each picture from the sensor and stores it; the ESP32 says "take one" and reads the bytes over SPI when it wants them. The sensor is set up over I2C. Wiring and a check of it: [examples/14_camera_probe](../examples/14_camera_probe/README.md).

- `components/arducam` is the driver: `arducam_set_mode()` (size, YUYV or JPEG), `arducam_capture()`, `arducam_fifo_read()`. The sensor's register values are read from Espressif's `esp32-camera` in `third_party/`.
- `frame_src_camera()` puts it behind `frame_src.h`: `begin` takes a picture, `read` fetches 16 lines from the camera's memory. A slow reader loses nothing, because the picture waits in the camera.
- The sensor can also compress to JPEG. `camera_streamer` serves those pictures as they are (`video.src = camera-mjpeg`), which needs no pipeline and no memory for the picture, whatever its size.
- **One picture ahead** (setting `cam.ahead`, on by default). The camera's memory holds one picture, and the ArduChip starts with the sensor's next whole picture, so waiting for a picture takes one to two of the sensor's pictures. Done in turns with sending, that gave 4.7 to 4.8 pictures a second at 800 x 600 with the sensor at half its clock (15 pictures a second). A JPEG of up to 40 KB is therefore read into memory whole (`arducam_capture_start()`, `arducam_capture_wait()`), the next picture is started, and the sensor makes it while the first one is sent: 7.1 to 7.4 a second, which is every second picture of the sensor. The last picture's times were then 0 to 26 ms waiting, 28 ms reading and 74 to 95 ms sending, so the network sets the rate: at the full clock the same stream gave 8.5. Measured on 2026-12-30 with pictures of 22 to 28 KB, `video.fps` 30, `cam.mains` 60, `cam.expo` 1 and one or two viewers, over 6 s each, on a phone's hotspot.
- SPI runs at 8 MHz, the ArduChip's limit: 1 MB a second. A 160 x 120 YUYV picture (38 KB) takes about 40 ms to read and a 320 x 240 one (154 KB) about 150 ms, both calculated, not measured.
- `camera_streamer` can also hand out the uncompressed pictures as they are (`video.src = camera-raw`), for looking at exactly what the camera delivers.
- Found on the board: the OV2640 sends nothing until it is set up; the ArduChip's timing register must be 0x00 with this set-up; the ArduChip reports 8 bytes more than a picture has.
- **Uncompressed pictures and the pixel clock.** With the sensor's pixel divider on "automatic", pictures arrived with the top bit (D7) of single bytes taken from the byte before: white turned grey in dots, colours flipped in dashes. The same stored picture read at 8, 4 and 1 MHz was the same every time, so this happens between the sensor and the ArduChip, not on SPI. On the sensor's colour bars 0.35 % of the bytes were wrong at 160 x 120, 2.2 % at 320 x 240 and 4 % at 640 x 480. A pixel clock of an eighth of the sensor's clock gave none in six pictures. A larger picture has more bytes in each line, so it gets there only by dividing the sensor's clock, which costs pictures a second: 63 at 160 x 120, 31 at 320 x 240, 8 at 640 x 480. Above 640 x 480 no clean values were found, and the driver refuses that for YUYV. The other edge of the pixel clock (COM10 bit 4) made the errors 4 to 20 times fewer but never none; the output drive (COM2) changed nothing. Why D7 is later than the other seven lines is not known; it may be this board. The table with its reasons is in `components/arducam/arducam.c` (`YUYV_CLOCK`).
- **Lines in dim light.** Thin horizontal lines with a blue or yellow tint, different ones in every picture: a whole row shifted by 3 to 12 counts in U and half of that the other way in V. This is the sensor's row noise, which its gain amplifies; the sensor reads one row at a time, so a disturbance at that moment shifts the whole row. In one clip of 118 pictures there were 13 such rows a picture at a mean brightness of 122 and 42 at 92 (correlation -0.80). Longer exposure and a lower gain ceiling are the cure and belong to the exposure settings, which are not written.
- **Exposure, gain and white balance.** The sensor controls all three itself; `arducam_set_tune()` only sets limits, so the ESP32 computes nothing and needs no picture in memory. What removes the tinted lines is a slower sensor clock (`slow`, the setting `cam.slow`), far more than a lower gain: at 160 x 120 in room light with Wi-Fi off, 12 pictures each, 12.8 rows a picture were tinted at the full clock (gain 5.8), 8.8 with the gain limited to 2 (and a picture half as bright), 0.8 at half the clock (gain 2.8) and 0.1 at a quarter (gain 1.3). The exposure stood at its longest every time. Why the clock matters more than the gain is not known. The price is the sensor's rate: 63, 31 and 16 pictures a second, which is still more than Wi-Fi carries uncompressed. The sensor's flicker values follow the divided clock. Not done: its automatic slowing in dim light (OmniVision's application notes give values), freezing exposure and gain, and colour gains set by hand.
- **White balance by the board.** The sensor's own white balance assumes that the scene averages to grey, and OmniVision's application notes say what follows: a large coloured object tints everything else. `cam3a` instead looks at 600 pixels of every picture as its bytes are read, counts those that are bright and nearly without colour, and steers the sensor's red and blue gains (manual white balance, DSP registers 0xC7, 0xCC and 0xCE) until the most common pale colour has none. The driver feeds it from `arducam_fifo_read()`, so every user of the driver gets it. Found on the way: the mean of all pale pixels is not enough, because a pale warm surface (plywood) beside a white wall cancelled the wall's green in the mean; and the gains that make white differ between the sensor's read-outs (blue 0x53 for pictures up to 400 wide, 0x68 above), so for JPEG, where the board sees no pixels, `arducam_calibrate_wb()` finds them on small uncompressed pictures from the same read-out before the JPEG pictures start. Measured on single pictures over the serial cable, one room, LED lamps: a white wall R 153, G 173, B 168 with the sensor's own and R 160, G 160, B 161 with the board's; in JPEG R 149, G 146, B 146 at 640 x 480. Not tried: daylight, mixed light, a scene without anything white (the gains then stay as they are), the live streams.
- Not done: sizes that are not 4:3, an error count for JPEG pictures (they decode, which is all that was checked), uncompressed pictures above 640 x 480.

Measured rates are in [measurements.md](measurements.md#video).

### Noise, flicker and exposure: written, not yet run on a camera

The four things below were written on 30 December 2026 without a camera at hand, from OmniVision's datasheet and application notes and the open drivers (esp32-camera, Linux, OpenMV). Their logic passes its tests on a computer; the builds pass. Every figure in the four points is calculated or comes from pictures made on a computer. `camera_streamer` switches the first and the third on for uncompressed pictures.

Seen on the board since, on the same day, by reading `/cam` while a stream of JPEGs of 800 x 600 ran in room light with `mains` 60 and the exposure set by the board: the frame was 707 lines long; the exposure stood at 353 lines (4 flickers) and later at 706 (8 flickers) at half the clock and at 706 (4 flickers) at the full clock, each a whole number of flickers; the gain was 1.1 to 1.4 and the sensor's brightness reading 45 to 49, inside its window of 44 to 50. At the full clock the pictures showed more of the sensor's noise than at half the clock, with the same exposure time (33 ms) and nearly the same gain (1.06 and 1.13); that was judged by eye and not counted. From this come the driver's limits for JPEG (`ARDUCAM_TUNE_JPEG_DEFAULT`: half the clock, `mains` 60, exposure by the driver), which hold until `arducam_set_tune()` is called; YUYV keeps the sensor's own control. A first look at the uncompressed stream with the first and the third point on showed a better picture, without figures. Not seen yet: whether the sensor's own exposure uses the longer frame (the second point was on in every run), `mains` 50, the filter's figures, and the on-device tests, which have not run since this was written.

- **An exposure of whole flickers** (`mains` 50 or 60 in `arducam_tune_t`, setting `cam.mains`). A lamp on 60 Hz mains flickers 120 times a second, and the picture shows no moving bands only if the exposure lasts a whole number of flickers. The frame of the smallest read-out is 336 lines, and the longest exposure, 335 lines, is 3.8 flickers at half the clock if the sensor reads 21168 lines a second (63 pictures a second of 336 lines, as counted on this board; the application notes assume 60). Up to 5 % of the lamp's swing then stays in the picture. With `mains` the driver adds lines to the frame in which the sensor reads nothing (registers 0x46 and 0x47 of the sensor bank), 18 at 160 x 120, so that 4 whole flickers fit (353 lines), sets the lines of one flicker (0x4F, 0x50: 88 for 60 Hz at half the clock) and their highest count (0x5A), and tells the sensor the mains frequency as given (0x0C) in place of letting it guess. The sensor then sends 5 % fewer pictures a second. The frame is lengthened by an eighth at most: with 50 Hz lamps at that size (3.2 flickers in a frame) and with 640 x 480 (15.2) it keeps its length, and the sensor is only told to stop at 3 or 15 flickers; whether it does in a dim room is not known. The line rate is the one figure all of this rests on: `arducam_measure_line_rate()` measures it, `tools/cam_lab.py HOST linerate` prints it, and the setting `cam.linehz` stores it.
- **The board sets the exposure** (`ae` `ARDUCAM_AE_FLICKERS`, setting `cam.expo 1`). No document says whether the sensor's own exposure control uses the added lines. If the exposure stays at 335 in a dim room, this takes it over: the sensor keeps its gain control (register 0x13 bit 0 cleared), and before every picture the driver reads the gain and the sensor's brightness reading and moves the exposure by one step if four pictures in a row asked for it (`cam3a_ae_step()`): longer while the gain would stay at 1.25 or above afterwards, shorter when the gain is at 1.0 and the picture still too bright, and below one flicker in halves for daylight. It needs no pixels, so it works for JPEG too. Whether the sensor's gain control behaves when it runs alone is not known.
- **A filter against grain** (`denoise`, setting `cam.tnr`, component `tnr`). Each byte of a YUYV picture is moved towards the same byte of the picture before, by a half (Y) or three quarters (U, V) of the way when they are close and not at all from a difference of 9 (Y) or 12 (U, V). It runs in the driver as the bytes are read, after the white balance has seen them, and needs the last picture in memory: 38400 bytes at 160 x 120, which is also the largest size it is used for (320 x 240 would need 154 KB, more than the largest free block). On pictures made on a computer, a noise of 1.3 counts in Y and 1.75 in U and V became 0.85 and 0.81; something that moved by 3 to 8 counts left a trail of 1 to 2 counts in the next picture, gone after four. JPEG cannot be filtered on this chip.
- **Holding the white balance** (`ARDUCAM_AWB_HOLD`, `cam.wb hold`, `/cam?wb=6`). A scene of one pale colour, such as a beige wall, cannot be told from a white wall in warm light, and the automatic balance slowly turns it grey. Hold keeps the gains it arrived at. The white balance now also leaves out a picture whose gain times exposure differs by more than an eighth from the last picture's, because the brightness is still moving then; never more than four pictures in a row.

What to check first when a camera is attached again, in this order (`tools/cam_lab.py HOST ...`, with `cam.lab 1`):

1. `regs -o out -t before`: the registers as the app sets them, for every undo.
2. `linerate 10`: the lines a second. Store the figure with `cam.linehz` if it is more than 1 % from 21168.
3. `flicker` in a dim room: the exposure should read 353 or 352 (4.00 flickers) and `band_y` should be lower than with `set mains=0`. If it reads 335, `set expo=1` and look again; if it stops at 176 or 264, the count in register 0x5A is not taken.
4. `tnr`: noise and tinted rows with the filter off and on, and a look at something that moves.
5. `wbwrites`: 0 changes of the gains in 100 pictures of a still scene.
6. `longframe`: whether the tinted rows follow exposure and gain or the clock, by a frame of 707 lines at the full clock. It decides whether half the clock is needed at all.
7. `bpc`: the sensor's correction of dark pixels, a cheap try.
8. `./run.sh app_tests test`: the tests named `arducam:` that need the camera's answers, and `/stats` of `camera_streamer` for the heap with the filter on and the rates with the longer frame. The handler of `/cam` holds about 250 bytes more on its task's stack than before (an estimate); `http_server_stack_free()` after `/cam?calibrate=1` shows what is left of the 4096.

## Connecting an OV2640

What the driver must provide is in [components/frame_src/camera/README.md](../components/frame_src/camera/README.md).

### Wiring (DevKit V1)

This is for an OV2640 on an 18-pin, 2.54 mm header board with its own voltage regulators, supplied with 3.3 V. Make sure the board has no AL422B FIFO chip, which needs a different way of reading.

| Camera | GPIO | Notes |
|---|---|---|
| D0 / Y2 (board label D2) | 36 | input-only pin, which is fine here |
| D1 / Y3 (D3) | 39 | |
| D2 / Y4 (D4) | 34 | |
| D3 / Y5 (D5) | 35 | |
| D4 / Y6 (D6) | 32 | |
| D5 / Y7 (D7) | 33 | |
| D6 / Y8 (D8) | 25 | |
| D7 / Y9 (D9) | 26 | |
| VSYNC | 27 | |
| HREF | 14 | |
| PCLK | 13 | |
| XCLK | 4 | leave unconnected if the board has its own oscillator |
| SIOD / SDA | 21 | |
| SIOC / SCL | 22 | |
| PWDN | GND | or a spare GPIO |
| RESET | 3V3 | or a spare GPIO |

GPIO 5, 16, 17, 18, 19 and 23 stay free. The camera driver uses I2S0.

- Put 100 to 470 µF across 3V3 and GND. Wi-Fi transmission and the camera together can pull the supply down far enough to reset the board.
- Keep the camera wires shorter than about 10 cm.
- Lower XCLK to 10 MHz if the picture is garbled.
- Add 4.7 kΩ pull-ups on SDA and SCL if the sensor is not found.
- GPIO 13 and 14 are JTAG pins, so JTAG cannot be used while the camera is attached. Use GDB over the serial line.

### Capture

- The plan is to reuse the OV2640 set-up of Espressif's `esp32-camera` (`sensors/ov2640.c`), fetched by `setup.sh` like the other third-party code.
- A whole 160 x 120 frame in YUYV is 38 KB and fits, so the stock driver with one frame buffer in internal RAM (`fb_location = CAMERA_FB_IN_DRAM`, `fb_count = 1`) is a good first step.
- A whole 320 x 240 frame is 154 KB and does not fit; the largest free block is about 110 KB. The I2S DMA path must hand over strips of 16 lines as they arrive.
- Slow the sensor's clock so that lines arrive no faster than they can be sent. A strip that is not taken in time should be dropped, not waited for.
- Core 0 runs Wi-Fi, lwIP and TLS. Capture and the pipeline belong on core 1.
