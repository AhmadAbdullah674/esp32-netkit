# Cameras

`frame_src_camera.c` is the frame source for the Arducam Mini 2MP Plus. It is a thin layer on `components/arducam`: `begin` takes a picture into the camera's own memory, `read` fetches lines from there. See [docs/video.md](../../../docs/video.md#the-arducam-mini-2mp-plus).

## A sensor on the parallel pins (not written)

A second kind of camera, such as an OV7670 or a bare OV2640, has no memory of its own: the ESP32 must take every pixel as the sensor sends it. A driver for one has to provide a `frame_src_t` (see `../include/frame_src.h`) as the other sources do:

| Call | What the driver does |
|---|---|
| `open` | Start the sensor (SCCB on GPIO 21/22), set size and YUV 4:2:2 output, report width, height and frame rate. |
| `begin` | Wait for the start of the next frame (VSYNC) and give its time. |
| `read` | Hand over the next lines, top to bottom, as YUYV: `width * 2` bytes a line. The pipeline asks for 16 lines at a time. |
| `end` | Drop what is left of the frame. |
| `close` | Stop the sensor and free everything. |

Notes for whoever writes it:

- A whole 320 x 240 frame in YUYV is 154 KB and does not fit in memory (largest free block about 110 KB). The driver must hand the frame over in strips of 16 lines as they arrive from the I2S DMA buffers.
- Slow the sensor's clock so that lines arrive no faster than the pipeline sends them. If a strip is not taken in time, return false from `read`: the pipeline finishes the picture in grey and sends a full picture next.
- The byte order must be Y0 U Y1 V. Set the sensor's register for it or swap in the driver.
- Pins, power and pull-ups: see the pin map in `docs/video.md`. That wiring uses GPIO 13 and 14, so there is no JTAG while it is attached.
