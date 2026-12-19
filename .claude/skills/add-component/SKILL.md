---
name: add-component
description: Add a shared component to components/, or wrap a third-party C library as one, with its public header, build file, on-device tests and documentation. Use when code should be reusable by several apps, or when a new protocol, driver or library is to become part of the kit.
---

# Add a component

1. **Check that it is needed.** Look at the table in `docs/architecture.md` and at `LATER.md`, which may already hold notes on the idea. Decide the layer: portable core, port layer or protocol (see "Layering rules" in `AGENTS.md`).

2. **Create the files:**

   ```
   components/<name>/
   ├── CMakeLists.txt
   ├── include/<name>.h
   └── <name>.c
   ```

   ```cmake
   idf_component_register(SRCS "<name>.c"
                          INCLUDE_DIRS "include"
                          PRIV_REQUIRES osal net_socket)
   ```

   Use `REQUIRES` only for components whose types appear in the public header, and `PRIV_REQUIRES` for the rest. `tools/kit.cmake` finds the folder by itself.

3. **Write the header first.** After the two SPDX lines that every file has, begin with a comment that says what the component does and shows typical use, then `#pragma once` and the `extern "C"` guard. `components/osal/include/osal.h` and `components/net_time/include/net_time.h` are good models. Keep ESP-IDF, FreeRTOS, lwIP and library headers out of it.

4. **Write the code.**
   - Use `osal` for tasks, mutexes and time, and `net_conn` or `net_socket` for connections.
   - Open TLS connections through `net_conn` or `net_tls`, not with mbedTLS or esp-tls directly. With `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y` a build stops if code other than `net_tls` opens TLS sessions (`docs/networking.md`).
   - Network components record failures with `net_set_error("text")` (a string constant) or `net_set_errorf()`.
   - Make the size of buffers visible as macros. Avoid large arrays on the stack; tasks here have 4 to 8 KB.
   - If build options are needed, add a `Kconfig` with a menu named "Kit: ..." as in `components/net_http/Kconfig`.

5. **Add tests:** `app_tests/main/test_<name>.c`, with `TEST_CASE("what is true", "[<name>]")`. Then edit `app_tests/main/CMakeLists.txt`: the file goes into `SRCS` and the component into `PRIV_REQUIRES`. Without the first, the tests are not built. Cover failures as well as success: a closed connection, a timeout, input that is too long. If the component allocates memory, check that the heap is back where it was. `test_net_socket.c` shows tests against a server on the same board.

6. **Run them** with the skill `test-on-board`, and measure the cost with the skill `analyze-size`.

7. **Document it:** a row in the component table of `docs/architecture.md`, behaviour and limits in `docs/networking.md` or `docs/video.md`, figures with their conditions in `docs/measurements.md`, the result in "Status on the board" in `docs/testing.md`, and what was left out in `LATER.md`. If users call it directly, add an example with the skill `new-app`.

## A third-party library

- Add a line to `THIRD_PARTY` in `setup.sh`: folder, git tag, repository, and the word `submodules` only if they are needed. Use a tag, never a branch. Running `./setup.sh` again fetches it into `third_party/`.
- If it is an ESP-IDF component as it comes, add its folder to `KIT_THIRD_PARTY` in `tools/kit.cmake`. Every app's build then sees it.
- If it is a plain C library, add `components/<name>/CMakeLists.txt` that builds the sources from `third_party/`. Copy the approach of `components/nanopb/CMakeLists.txt`, including the check that is skipped while `CMAKE_BUILD_EARLY_EXPANSION` is set, so that apps which do not use the library build without it.
- Do not patch the library and do not commit its source. Check that its licence is compatible with Apache-2.0.
