---
name: new-app
description: Create a new app or numbered example for the ESP32 on top of the kit's components, with its build files, main.c skeleton, configuration and README. Use when asked to start an app, add an example, or write firmware that uses Wi-Fi, HTTP, WebSocket, gRPC, protobuf or storage from this repo.
---

# New app or example

Do not use `idf.py create-project`: the result misses the kit's components, board settings and partition table.

1. **Choose the place.** An example is `examples/NN_<name>/` with the next free number. A larger app is `apps/<name>/`, like `apps/camera_streamer/`. Run `./run.sh list` to see what exists.

2. **Create the files**, or copy them from the closest example without `build/` and `sdkconfig`. Each `CMakeLists.txt` and source file starts with the two SPDX lines the existing ones have.

   `CMakeLists.txt` (`../../tools` is right for folders under `examples/` and `apps/`):

   ```cmake
   cmake_minimum_required(VERSION 3.22)

   # Repo components, board settings and configuration defaults.
   include(../../tools/kit.cmake)

   include($ENV{IDF_PATH}/tools/cmake/project.cmake)
   # Build only main and what it depends on.
   idf_build_set_property(MINIMAL_BUILD ON)
   project(NN_name)
   ```

   `main/CMakeLists.txt`, listing every component whose header is included, and `diag` so that `./run.sh <app> debug` works:

   ```cmake
   idf_component_register(SRCS "main.c"
                          PRIV_REQUIRES storage net_wifi net_provision net_http osal diag)
   ```

   `sdkconfig.defaults`:

   ```
   # Wi-Fi start-up and file access need more stack than the 3.5 KB default.
   CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192
   # Lets diag list every task with its stack headroom.
   CONFIG_FREERTOS_USE_TRACE_FACILITY=y
   ```

3. **Write `main/main.c`.** Start with a comment that says what the app does and which `run.sh` commands it needs. The usual order in `app_main()`:

   ```c
   if (!storage_mount()) { printf("storage: mount failed\n"); return; }
   net_provision_serial(3000);              /* setup prompt: wifi, set, put */
   if (!net_wifi_connect(30000)) { printf("Wi-Fi: %s\n", net_wifi_last_error()); return; }
   net_time_sync(10000);                    /* only for TLS; needs net_time in PRIV_REQUIRES */
   ```

   Read addresses and other settings with `storage_kv_get()`; do not write them into the source. Check every return value and print the reason from `net_last_error()`. Read the header of each component before calling it.

4. **For TLS,** the board needs the server's root certificate as `certs/root_ca.pem` in its storage: `./run.sh <app> put-file LOCAL certs/root_ca.pem`. `examples/06_https_get` shows a client, `examples/08_http_server` a server. An app with several TLS connections open at once can put `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y` into `sdkconfig.defaults`, which saves about 20 KB of heap for each. It must then open TLS connections through the kit's components only, or the build stops; read "Getting more memory or speed" in `docs/networking.md` first.

5. **For protobuf,** add `nanopb` to `PRIV_REQUIRES`, put `kit_proto("name.proto")` after `idf_component_register()`, and give sizes in `name.options`. `examples/11_protobuf` is the model.

6. **Build** with `./run.sh <app> build`. After a change to `sdkconfig.defaults`, run `./run.sh <app> clean` first. Then look at `./run.sh <app> size`.

7. **Run it** if a board is attached: `./run.sh <app> flash`, then read the serial output. `./run.sh <app>` opens a monitor that does not end by itself.

8. **Write `README.md`** like the other examples: what it shows, what it needs, the commands, and "Expected output". Take the output from a board. If it has not run on one, say so there. Replace addresses, network names and MAC addresses with placeholders.

9. **For an example,** add it to the lists in the top-level `README.md` and in `ESP32_GUIDE.md`. `./run.sh list` finds it by itself.
