# Boards

A board is a folder under `boards/`. `BOARD=<name>` in front of `run.sh` or `analyze.sh` selects it:

```bash
BOARD=esp32s3_devkitc ./run.sh 04_wifi
BOARD=esp32s3_devkitc ./analyze.sh 04_wifi size
```

Without `BOARD`, the board is `devkit_v1`.

| Folder | Board | Status |
|---|---|---|
| `devkit_v1` | ESP32 DevKit V1: ESP32, 4 MB flash, no PSRAM | all tests and examples have run on it |
| `esp32s3_devkitc` | ESP32-S3-DevKitC-1 with module N8 or N8R8: ESP32-S3, 8 MB flash, with or without 8 MB of PSRAM | builds; **not tested on hardware** |

## What describes a board

ESP-IDF has no devicetree. If you come from Zephyr, this is where to look instead:

| Zephyr | Here |
|---|---|
| `west build -b <board>` | `BOARD=<name> ./run.sh <app>` |
| the board folder with its `.dts` and `_defconfig` | `boards/<name>/` |
| chip, flash size, PSRAM | `boards/<name>/sdkconfig.defaults` (Kconfig options) |
| `fixed-partitions` in the devicetree | `boards/<name>/partitions.csv` |
| an app's `prj.conf` | the app's `sdkconfig.defaults` |
| pins, buses and devices in the devicetree | C code: the structure given to a driver when it starts |
| an overlay for one app | a Kconfig option or a setting of the app |

## Pins

Nothing about pins is in the board folders. The one component that uses GPIO pins, `arducam`, gets their numbers from its caller. An app or driver that needs pins should get them in one of these ways, and not as numbers spread over the code:

- **An app for one board:** `#define` lines at the top of `main.c`.
- **A driver in `components/`:** a structure with the pin numbers that the caller fills in.
- **An app for several boards:** a `Kconfig` file in the app's `main/` folder with one `int` option for each pin. A board's `sdkconfig.defaults` can then set values, and the code reads `CONFIG_<NAME>`.

Which pins are free depends on the chip. On the ESP32, GPIO 6 to 11 belong to the flash chip and 34 to 39 are inputs only. On an ESP32-S3 with octal PSRAM, GPIO 35 to 37 belong to the PSRAM. The pins of an OV2640 camera on the DevKit V1 are in [video.md](video.md#wiring-devkit-v1), and those of an Arducam Mini 2MP Plus in [14_camera_probe](../examples/14_camera_probe/README.md#wiring-devkit-v1).

## Add a board

1. **Copy the closest folder:** `cp -R boards/devkit_v1 boards/my_board`. Use small letters, digits and underscores, because the name becomes part of a folder name.

2. **Edit `sdkconfig.defaults`.** Keep only what belongs to the board. For example:

   ```
   # The chip. Leave this out for the original ESP32.
   CONFIG_IDF_TARGET="esp32s3"
   # 2MB, 4MB, 8MB, 16MB, ...
   CONFIG_ESPTOOLPY_FLASHSIZE_8MB=y
   # Use partitions.csv from this folder.
   CONFIG_PARTITION_TABLE_CUSTOM=y
   # Only with PSRAM. Octal PSRAM is on modules whose name ends in R8; leave the second line out for quad PSRAM.
   CONFIG_SPIRAM=y
   CONFIG_SPIRAM_MODE_OCT=y
   ```

   To find out what a board has, run `. ./env.sh` and then `python -m esptool flash-id`. It shows the chip and the flash size and changes nothing on the board.

3. **Edit `partitions.csv`** to fit the flash size. Keep the names `nvs`, `phy_init`, `factory` and `app_data`; `storage` looks for `app_data` by name. The app partition must start at a multiple of 64 KB, and the others at a multiple of 4 KB.

4. **Install the compiler for the chip,** if it is not the original ESP32:

   ```bash
   ./setup.sh esp32,esp32s3
   ```

5. **Build, then test:**

   ```bash
   BOARD=my_board ./run.sh 01_hello
   BOARD=my_board ./run.sh 04_wifi          # enter the Wi-Fi name and password
   BOARD=my_board ./run.sh app_tests test
   BOARD=my_board ./run.sh integration
   ```

6. **Add the board to the table above** with what ran on it. If no hardware was at hand, say so.

Each board other than `devkit_v1` builds in a folder of its own, `build_<board>/`, with its own `sdkconfig`, so switching between boards needs no clean. After a change to a board's files, run `./run.sh <app> clean`, which deletes the builds of all boards.

With `idf.py` directly, give the same three things: `idf.py -B build_my_board -D BOARD=my_board -D SDKCONFIG=build_my_board/sdkconfig build`.

## What to expect from other chips

- **The setup prompt needs a UART console.** On boards with two USB sockets, such as the ESP32-S3-DevKitC-1, use the one marked UART. `net_provision` does not support the chip's own USB port as a console yet.
- **PSRAM is off in an app without network components,** such as `02_tasks`, also when the board's file switches it on. The kit builds only the components an app needs, and nothing there needs the PSRAM driver. The build says `unknown kconfig symbol 'SPIRAM_...'` and is fine otherwise. To use PSRAM in such an app, add `esp_psram` after `PRIV_REQUIRES` in its `main/CMakeLists.txt`.
- **Wi-Fi is required** for the network components. The ESP32-H2 and ESP32-P4 have none of their own.
- **RISC-V chips** (ESP32-C3, C6 and others) have not been tried. They have one core for apps, so use `OSAL_CORE_ANY`. The commands `stack` and `calls` of `analyze.sh` read Xtensa code only.
- **The figures in [measurements.md](measurements.md)** are for the DevKit V1.
