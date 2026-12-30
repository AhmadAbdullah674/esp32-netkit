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

The pins are `#define` lines at the top of `main/main.c`. Jumper wires of 10 to 20 cm are meant to do; the last step shows whether they carry the fastest clock.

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
| `sensor clock` | the ArduChip sees the sensor start pictures | the camera board itself |
| `capture` | a picture is complete in the FIFO within 3 s | the camera board itself |
| `FIFO rewind` | the first 4096 bytes of the picture are the same when read twice | the SPI wires |
| `FIFO in pieces` | they are also the same when read 256 bytes at a time | (tells the driver how it may read) |
| `Clocks` | (never fails) lists the errors at each SPI and I2C clock | shorter wires, or use a slower clock |

The picture is taken with the sensor's settings after a reset, so its size and content mean nothing yet. The step only shows that pixels travel from the sensor to this device.

## Expected output

This example was built but has not run on a board yet. The lines below show the form of the output; the figures in them are placeholders.

```
CAMERA PROBE: Arducam Mini 2MP Plus
OK   I2C bus          1 device(s): 0x30
OK   sensor           OV2640, maker 0x7FA2, product 0x26, version 0x42
OK   SPI bus          ArduChip revision 0x.. answers in mode 0 at 1000000 Hz
OK   sensor clock     . picture start(s) seen in 0.5 s
OK   capture          ...... bytes in the FIFO after ... ms
     first bytes:     .. .. .. .. .. .. .. .. .. .. .. .. .. .. .. ..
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
