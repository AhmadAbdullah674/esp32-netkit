# 14_camera_probe

Checks that an Arducam Mini 2MP Plus is wired correctly, step by step, and says what to look at when a step fails. Uses the `arducam` component. Needs no Wi-Fi.

The camera board has an OV2640 sensor, set up over I2C, and an ArduChip that stores each picture in its own 8 MB of memory (a FIFO) and hands it out over SPI.

## Wiring (DevKit V1)

In the order of the camera's header:

| Header pin | Camera | ESP32 |
|---|---|---|
| 1 | CS | GPIO 5 |
| 2 | MOSI | GPIO 23 |
| 3 | MISO | GPIO 19 |
| 4 | SCLK | GPIO 18 |
| 5 | GND | GND |
| 6 | VCC | 3V3 |
| 7 | SDA | GPIO 21 |
| 8 | SCL | GPIO 22 |

The pins are `#define` lines at the top of `main/main.c`. Ordinary jumper wires did; the last step shows whether yours carry the fastest clock.

## Run

```bash
./run.sh 14_camera_probe             # build, flash, open the monitor (Ctrl+] exits)
```

## What it checks

| Step | Passes when | If it fails, look at |
|---|---|---|
| `I2C bus` | a device answers at address 0x30 | VCC, GND, SDA, SCL |
| `sensor` | the device says it is an OV2640 | another device on the bus |
| `SPI bus` | the ArduChip returns 64 values written to its test register, at 1 MHz | CS, MOSI, MISO, SCLK |
| `YUYV rate`, `JPEG rate` | the ArduChip sees the sensor start pictures | the camera board itself |
| `YUYV length` | a 160 x 120 picture of the sensor's colour bars has 38400 bytes | the driver's set-up of the sensor |
| `YUYV order` | the yellow and the blue bar have the values of the byte order Y U Y V | the driver's set-up of the ArduChip |
| `JPEG marks` | a real 320 x 240 picture starts with FF D8 and holds the end mark FF D9 | the SPI wires |
| `FIFO rewind` | the first 4096 bytes of the JPEG are the same when read twice | the SPI wires |
| `FIFO in pieces` | they are also the same when read 256 bytes at a time | the SPI wires |
| `Clocks` | (never fails) lists the errors at each SPI and I2C clock | shorter wires, or use a slower clock |

A capture line gives the time from "take a picture" to "the picture is complete in the camera's memory", not the time to read it.

## Expected output

From a DevKit V1 with jumper wires (their length was not measured), 29 December 2026. The colour values and the length of the JPEG differ a little from run to run; three runs gave 4112 to 4160 bytes.

```
CAMERA PROBE: Arducam Mini 2MP Plus
OK   I2C bus          1 device(s): 0x30
OK   sensor           OV2640, maker 0x7FA2, product 0x26, version 0x42
OK   SPI bus          ArduChip revision 0x73 answers in mode 0 at 1000000 Hz
OK   YUYV rate        63 picture start(s) seen in 1 s
     YUYV capture     38400 bytes in the FIFO after 30 ms
OK   YUYV length      38400 bytes, 38400 expected for 160 x 120
     Y U Y V in the middle of each of 8 bars:
      DE75DC7B CE00D07F ACBBAB00 9E009E00 49FE4AFE 3C3E38FE 1CFE1C71 0F7E0D7E
OK   YUYV order       yellow is CE 00 D0 7F, blue is 1C FE 1C 71
OK   JPEG rate        63 picture start(s) seen in 1 s
     JPEG capture     4128 bytes in the FIFO after 20 ms
     first bytes:     FF D8 FF E0 00 10 4A 46 49 46 00 01 01 01 00 00
OK   JPEG marks       start mark at byte 0, end mark ends at byte 4124 of 4128
OK   FIFO rewind      0 of 4096 bytes differ when read a second time
OK   FIFO in pieces   0 of 4096 bytes differ when read 256 at a time
Clocks:
     SPI  1000000 Hz: 0 of 256 register errors, 0 of 4096 FIFO byte errors
     SPI  2000000 Hz: 0 of 256 register errors, 0 of 4096 FIFO byte errors
     SPI  4000000 Hz: 0 of 256 register errors, 0 of 4096 FIFO byte errors
     SPI  8000000 Hz: 0 of 256 register errors, 0 of 4096 FIFO byte errors
     I2C   100000 Hz: 0 of 100 identity reads failed
     I2C   400000 Hz: 0 of 100 identity reads failed
     fastest without an error: SPI 8000000 Hz, I2C 400000 Hz
CAMERA PROBE PASSED
```

ESP-IDF's I2C driver prints its own error lines when a device does not answer. They come before the `FAIL` line that explains them.

## What the first runs taught

- After a reset the OV2640 sends no pictures. It has to be set up first (`arducam_set_mode()`).
- The ArduChip's timing register must be 0x00 for this set-up. With the value 0x02 of Arducam's own example, every capture ended after 21 ms with 8 bytes: the gap between two pictures.
- The ArduChip (revision 0x73) reports 8 bytes more than the picture has. `arducam_capture()` takes them off.
- A read of the FIFO has no filling byte at its start, and goes on where the last one ended.
