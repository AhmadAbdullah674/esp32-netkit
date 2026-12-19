# Camera driver (not written yet)

This folder is kept for the OV2640 driver. Until the driver is written, `frame_src_camera()` returns NULL and the video pipeline is fed by `frame_src_http()` (frames from a computer) or `frame_src_synth()` (a test pattern).

## What the driver has to provide

One `frame_src_t` (see `../include/frame_src.h`), exactly as the other two sources do:

| Call | What the camera driver does |
|---|---|
| `open` | Start the sensor (SCCB on GPIO 21/22), set size and YUV 4:2:2 output, report width, height and frame rate. |
| `begin` | Wait for the start of the next frame (VSYNC) and give its time. |
| `read` | Hand over the next lines, top to bottom, as YUYV: `width * 2` bytes a line. The pipeline asks for 16 lines at a time. |
| `end` | Drop what is left of the frame. |
| `close` | Stop the sensor and free everything. |

Nothing else in the pipeline changes: `camera_streamer` picks the source in one place.

## Notes for whoever writes it

- A whole 320 x 240 frame in YUYV is 154 KB and does not fit in memory (largest free block about 110 KB). The driver must hand the frame over in strips of 16 lines as they arrive from the I2S DMA buffers; that is why `read` exists instead of "give me the frame". At 160 x 120 (38 KB) the stock `esp32-camera` driver with one frame buffer would do for a first step.
- Slow the sensor's clock so that lines arrive no faster than the pipeline sends them. If a strip is not taken in time, return false from `read`: the pipeline finishes the picture in grey and sends a full picture next.
- The byte order must be Y0 U Y1 V. The OV2640 can deliver other orders (UYVY); set the register for YUYV or swap in the driver.
- Pins, power and pull-ups: see the pin map in `docs/video.md`. The camera uses GPIO 13 and 14, so there is no JTAG while it is attached.
- Third-party code (`espressif/esp32-camera` for the sensor setup) is fetched by `setup.sh` into `third_party/` like the other libraries, not by the component manager.
