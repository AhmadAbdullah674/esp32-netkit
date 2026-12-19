# 01_hello

Prints "Hello world!", which chip the board has and how much memory is free, then counts down 10 seconds and restarts. It uses none of the kit's components: run it first, to check that the toolchain, the cable and the board work.

The program is Espressif's `hello_world` example from ESP-IDF (CC0-1.0).

## Run

```bash
./run.sh 01_hello             # build, flash, open the monitor (Ctrl+] exits)
```

## Expected output

```
Hello world!
This is esp32 chip with 2 CPU core(s), WiFi/BTBLE, silicon revision v3.1, 4MB external flash
Minimum free heap size: <number> bytes
Restarting in 10 seconds...
Restarting in 9 seconds...
...
Restarting now.
```

The silicon revision depends on your chip.

## If it does not work

- `No serial port found`: use a USB cable that carries data (some only charge), and check that the board's power light is on.
- `Several serial ports found`: choose one with `ESPPORT=/dev/... ./run.sh 01_hello`.
- Permission denied on the port (Linux): add yourself to the `dialout` group and log in again.
- The upload stops at `Connecting...`: hold the board's BOOT button until the upload starts.
