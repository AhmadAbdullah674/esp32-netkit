# Contributing

Bug reports, fixes, new examples and new components are welcome. For anything large, open an issue first. [LATER.md](LATER.md) lists ideas that nobody has started.

## Build and test

```bash
./setup.sh                    # once
./run.sh 06_https_get build   # build one app
./run.sh app_tests test       # the tests on the board
./run.sh integration          # the tests against this computer, for network changes
```

The tests run on an ESP32 DevKit V1 (see [docs/testing.md](docs/testing.md)). A change to a component is done when its tests pass on the board. If you have no board, say so in the pull request, and say what you did check.

Wi-Fi credentials: `./run.sh 04_wifi` asks for them once and stores them on the board.

## Rules for the code

- The kit's components and examples are written in C, without Arduino. Your own apps can be C++: the public headers have `extern "C"` guards, and `examples/12_cpp` shows one. Follow the style of the file you are in.
- Apps call the kit's components, not FreeRTOS or `esp_*` functions.
- `h264_ipcm`, `fmp4` and `video` are plain C without operating system calls; keep them so.
- Small beats complete. If a change adds noticeable flash, give the difference: `./analyze.sh <app> size-save` before, `./analyze.sh <app> size-diff` after.
- A call that fails says why in plain words (`net_last_error()` and the like).
- TLS connections are opened through `net_tls` and the components on top of it. With `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y` the build stops if other code opens them ([docs/networking.md](docs/networking.md#the-build-check-for-dynamic-tls-buffers)). After a change to that check or to the TLS code, run `./run.sh integration tls-check`; it needs no board.
- The shell scripts must work with bash 3.2 and the BSD tools of macOS.
- New source files start with the two SPDX lines the others have. Code copied from another project keeps its own copyright and licence notice, and the pull request says where it came from.

## Add an example

1. Copy the files of the closest one, without its build folder, and change the name in `project(...)` in its `CMakeLists.txt`. For anything with Wi-Fi start from `04_wifi`, whose `sdkconfig.defaults` gives the main task enough stack:

   ```bash
   mkdir examples/NN_name
   cp -R examples/04_wifi/CMakeLists.txt examples/04_wifi/sdkconfig.defaults examples/04_wifi/main examples/NN_name/
   ```
2. List the components it uses after `PRIV_REQUIRES` in `main/CMakeLists.txt`.
3. Keep it short (about 100 lines of code) and write a README with the commands and the output, copied from a real board.
4. Add a line to the table in the main [README](README.md).

`./run.sh list` finds it by itself.

## Add a component

1. Make `components/<name>/` with a `CMakeLists.txt`, the source, and `include/<name>.h`. The header explains how to use it, with a short piece of code.
2. Write its tests in `app_tests/main/test_<name>.c`, and add the file and the component to `app_tests/main/CMakeLists.txt`. Tests that need the computer as the other end go into `app_tests/integration/main/`.
3. Add an example, and a line to the table in the main [README](README.md).

Third-party code is not copied into the repository: name it, with a fixed version, in `THIRD_PARTY` in `setup.sh`.

## Do not commit

- `wifi-cred.txt` or any copy of it, passwords, keys, or anything in `certs/`
- `esp-idf/`, `third_party/`, `.tools/`, `build*/`, `sdkconfig` (change `sdkconfig.defaults` instead)
- your network name, the board's MAC address or a public IP address, in output you paste into a README

Look at `git status` and `git diff --staged` before each commit: `.gitignore` covers the usual names, not every copy you may have made.

## Licence

The project is under the Apache License 2.0. By sending a contribution you agree that it is under the same licence, and you confirm that you have the right to give it.
