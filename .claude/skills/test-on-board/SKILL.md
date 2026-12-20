---
name: test-on-board
description: Build, flash and run the on-device tests on an attached ESP32, read the result, and find the cause of a failure, crash or hang. Use after changing a component, when asked to test or verify something on hardware, or when a test run fails.
---

# Test on the board

1. **Look for a board:** `ls /dev/tty.usbserial-* /dev/tty.SLAB_USBtoUART* /dev/tty.usbmodem* /dev/ttyUSB* /dev/ttyACM* 2>/dev/null`. With several ports, put `ESPPORT=/dev/...` in front of each command. If there is none, run `./run.sh app_tests build` and `./run.sh app_tests/integration build`, and report that the tests were built and not run. `./run.sh integration tls-check` needs no board and can run in any case.

2. **Choose the project:**

   | Change | Run |
   |---|---|
   | any component | `./run.sh app_tests test` |
   | a network component, or `net_wifi` | also `./run.sh integration` |
   | `net_tls`, `net_ws_h2`, or the memory a connection takes | also `./run.sh integration stress` |
   | `tools/kit.cmake`, `tools/kit_tls_check.cmake`, `tools/tls_users.py`, `net_tls`, or a `*_esp.c` variant | also `./run.sh integration tls-check` (no board; it flashes nothing) |
   | TLS certificate checks, DNS, large reply headers | also `./run.sh internet` |
   | `frame_src`, `h264_ipcm`, `fmp4`, `video`, `stream_http` | also `./run.sh camera_streamer flash`, then `./run.sh camera_streamer video-check` (needs ffmpeg) |

   Each of the others flashes the board and replaces the app on it. Stored settings stay. The first build takes several minutes; give the command a long time limit or run it in the background. `test` waits up to 300 s for the result after flashing; a number after it changes that (`./run.sh app_tests test 600`).

3. **Wi-Fi credentials.** Without them the Wi-Fi tests in `app_tests` are ignored, and the integration tests cannot work. If `wifi-cred.txt` exists in the repo root, `./run.sh 04_wifi wifi-set` stores its content on the board. Do not open or print that file. If it does not exist, ask the user to create it.

4. **Read the result.** Success is exit code 0, with `N Tests 0 Failures M Ignored` and `APP_TESTS DONE: PASS` in the output. Report the three numbers, and say which tests were ignored and why. Check the line `heap integrity:` too. `tls-check` is different: it builds a combination that must be refused, and success is exit code 0 with `TLS CHECK TEST PASSED`.

5. **If it fails:**

   | Sign | Meaning and next step |
   |---|---|
   | `...:LINE:<test name>:FAIL: <reason>` | an assertion; start at that line. The text often comes from `net_last_error()` |
   | `Guru Meditation Error` and `Backtrace:` | a crash: `./run.sh app_tests decode 0x400d... 0x400d...` gives file and line |
   | `Task watchdog got triggered` and `Backtrace:` | not a crash: one core was busy for 5 s. Normal during the stress tests; elsewhere look for a task that never waits |
   | `no test result within ... s` | a hang, or a board that restarts again and again; the last test named in the output is the place to look |
   | stack overflow, or a crash in unrelated code | look at `stack_free` in the `[diag]` lines, and at `./analyze.sh app_tests stack` |
   | `Waiting for the board: in use by ...` | not a failure: another `run.sh` command uses the board, and this one goes on when that has ended |
   | `is in use by ...` or `is still in use by ...` | a monitor, GDB or another program holds the board; ask the user to close it, do not stop it yourself |
   | `Failed to connect to ESP32` | hold the BOOT button while flashing starts |
   | `No route to host` in the server checks | macOS has not given the terminal the Local Network permission |
   | a new file's tests do not appear | the file is missing from `SRCS` in `main/CMakeLists.txt` |
   | a changed default has no effect | `./run.sh app_tests clean`, then build again |
   | `ERROR: TLS check failed` at the end of a build | the build has `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y` and code other than `net_tls` that opens TLS sessions; the message names it and the two ways out. Do not work around the check (`docs/networking.md`) |
   | `a TLS record does not fit its buffer` in a stress run | what `net_tls` answers with `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y`; two live tests expect it, see `docs/testing.md` |
   | `CORRUPT HEAP` in a stress run | something wrote past a heap block; the stress build checks that (`tools/sdkconfig.heap_check`). If it follows a TLS error, see whether `./setup.sh apply-patch` says `Already applied` |

   `docs/testing.md` lists results that are known to be unreliable. Repeat a run to see whether a failure is stable, and report both runs. Do not weaken a test to make it pass.

6. **Keep the record.** If a part ran on the board for the first time, update "Status on the board" in `docs/testing.md`, and put new figures into `docs/measurements.md`. Leave addresses, network names and MAC addresses out.
