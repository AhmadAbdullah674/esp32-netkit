# Later: deferred features and nice-to-haves

Nothing here is being worked on at present. Remove an item when it is done, and put what was decided or measured into [docs/](docs/).

## Deferred features

### Multi-app boot
Several apps on one board, with a choice of which one boots.
- The bootloader cannot boot an app from a LittleFS file: code runs in place from flash and needs one contiguous raw partition.
- Standard way: several app partitions (`factory`, `ota_0`, `ota_1`, ...) plus an `otadata` partition that records which one boots.
- Alternative: keep app images as files in LittleFS and copy the chosen one into an app partition, then reboot. Each switch rewrites the partition (flash wear), and 4 MB leaves little room for images.
- Loading code into RAM at run time (ELF loader) is only practical with PSRAM.
- Cost: changes the partition table. On 4 MB, two 1.5 MB app slots leave about 900 KB for files.

### OTA (over-the-air update)
- Needs two app slots and `otadata`, the same layout change as multi-app boot. Decide both together.
- Add rollback: the new app must confirm it works, otherwise the bootloader returns to the previous one.

### More boards
- Run the tests on an ESP32-S3-DevKitC-1. `boards/esp32s3_devkitc` builds and has not been on hardware.
- A board folder for ESP32-WROVER (PSRAM), and a first try with a RISC-V chip.
- The S3 can also run Espressif's software H.264 encoder, which compresses. The kit's own, `h264e`, should run there as it is, and with PSRAM it can keep the last picture at larger sizes.

### Protecting stored secrets
- `app_data` is unencrypted: Wi-Fi password, keys and certificates can be read out of the flash chip.
- Options: ESP-IDF flash encryption (encrypts app and data partitions; enabling it burns eFuses and cannot be undone), or encrypting only the secret files with a key held in eFuse.

### Preloaded files
- Build a LittleFS image from a `data/` folder at build time and flash it with the app (`littlefs_create_partition_image` from the LittleFS component), e.g. to ship a root CA. Needs a host tool to build the image.

### Wi-Fi extras
- WPA2/WPA3-Enterprise (company networks with a login server and certificates). Its TLS runs inside the Wi-Fi code and not through `net_tls`, so it cannot be combined with `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y`: the build check stops such a build ([docs/networking.md](docs/networking.md#the-build-check-for-dynamic-tls-buffers)).
- Tune the Wi-Fi buffer counts (starting points in [docs/networking.md](docs/networking.md#getting-more-memory-or-speed)) and measure the heap gained.
- Measure what WPA3 support costs in flash; switch it off if space gets tight.

### HTTP, WebSocket, TLS

Gaps against Espressif's clients and server, left out so far to stay small:

- Request bodies of unknown length (chunked upload). `http_client_begin()` needs the length; `esp_http_client` takes -1.
- Following redirects, and Basic/Digest authorisation helpers (today: read the `Location` header or add the `Authorization` header by hand).
- A separate 414 for an over-long address (today 431 covers address and headers together).

Known failures of the Espressif variants (`./run.sh integration espressif`), not being worked on:

- `esp_http_server` does not answer `Expect: 100-continue`; a client that waits for it gets 408.
- One connection dropped with 6 clients at once on the Espressif server.
- `wss://` through `esp_transport_ws`: certificate length corrected in `net_ws_esp.c`, not run on the board since.
- The Kconfig help of `NET_WS_IMPL_ESPRESSIF` lists the differences as they were read in ESP-IDF v6.0. v6.0.3 changed `esp_transport_ws`: it now refuses frames with reserved bits, and reports data that came with the handshake reply. The help text still says otherwise, and neither change has been checked on the board.

Tests:

- Internet tests: a test that a site signed by another root is refused (the refusal is tested against the computer's bad certificates in the integration tests, not against a public site).
- The computer loses stretches of the board's serial output during a run: 64 bytes of 0xFF in place of text, once or twice in each of the seven integration runs of 19 December 2026, and once several seconds of lines including `SERVER TEST READY`, which made the server test time out. The heap check on the board passes. Cause not found; a rerun passes. Worth trying a lower rate than the flashing speed, another cable, or reading the result over the network.

Other work:

- Setup prompt: a command to remove a setting or a file (today a value can only be replaced), and files larger than 16 KB for `put` (it holds the whole file in memory until the CRC is checked).
- `08_http_server`: the page was checked with a script, not yet in a browser on a phone; a browser does not trust the test root, so `https://` shows a warning there.
- Trim the mbedTLS configuration (about 154 KB of flash now): only the cipher suites and curves in use, no TLS server unless the app serves HTTPS. Report the sizes before and after.
- A TLS handshake takes 1.4 to 1.7 s (ECDHE-ECDSA P-256 in software). Try session resumption for reconnects, and measure RSA with the hardware accelerator.
- TLS 1.3, client certificates (mutual TLS) from `certs/client.pem` and `certs/client.key`. The names are defined in `storage.h`, and nothing uses them yet.
- Move to ESP-IDF v6.2 once it is released (`IDF_VERSION` in `setup.sh`; so far there is only v6.2-beta1). It corrects the receive side of the problem with `CONFIG_MBEDTLS_DYNAMIC_BUFFER` that the next item describes. Then look again at `components/net_tls/net_tls_dynamic.c`, which says what the kit does itself meanwhile, and at `tools/patches/`: the patch for the send side must fit the new version, or go if ESP-IDF has corrected that too (v6.2-beta1 has not). As with every change of version: run all tests and measure again.
- `CONFIG_MBEDTLS_DYNAMIC_BUFFER` as the default for every app. It saves about 20 KB for each open TLS connection and passes all integration tests (`./run.sh integration stress`). Two things speak against it. ESP-IDF up to v6.1.1 has a security hole there that only `net_tls` closes (`components/net_tls/net_tls_dynamic.c`), so wait for a release with the correction (v6.2-beta1 has most of it). And a record can arrive when no block of its size is free. A pool of one or two 16 KB blocks reserved at boot (`CONFIG_MBEDTLS_CUSTOM_MEM_ALLOC`) should settle that.
- `TLS receive failed (-0x7180)` could say in plain words that a record arrived damaged.
- Smaller TLS buffers when the server supports it (maximum fragment length; see [docs/networking.md](docs/networking.md#getting-more-memory-or-speed)).
- WebSocket: send from one task while another receives (needs a lock around sending and an answer to whether mbedTLS allows it); answer pings that arrive in the middle of a streamed send.
- HTTP server: request bodies sent with chunked encoding (now answered with 411); a limit on how long one client may hold a connection; passwords or client certificates.

### Video (`camera_streamer`)
- `camera_streamer` works one picture ahead only for streams of JPEGs up to 40 KB (`cam.ahead`). Not done: the same for uncompressed pictures of 160 x 120, which would take a second 38 KB; and every picture of the sensor in place of every second one, which needs the ArduChip to store several pictures in a row while the first is read, and nobody has checked that it can.
- The Arducam Mini 2MP Plus works in `camera_streamer` in three modes (`video.src` `camera`, `camera-mjpeg`, `camera-raw`). The sensor's exposure, gain and white balance have limits that can be set (`arducam_set_tune()`, settings `cam.slow`, `cam.ae`, `cam.gain`, `cam.wb`), and a slower sensor clock removes the tinted lines of dim light ([docs/video.md](docs/video.md#the-arducam-mini-2mp-plus)). White balance is worked out by the board from the pictures (`cam3a`), also for JPEG (`arducam_calibrate_wb()`), and the flicker values follow the divided clock with the sensor finding 50 or 60 Hz itself (OmniVision's application notes; set, not checked under a 50 Hz lamp). Still to do there: none of the tests in `app_tests` for `arducam` and `cam3a` has run on the board (`cam3a`'s pass on a computer); the white balance in daylight, in mixed light and with nothing white in view; repeating the JPEG white balance by itself when the light changes; noise on the camera (see the next item); the sensor's automatic slowing in dim light (COM1 bits 7:6 with register 0x0F), all with values in OmniVision's "OV2640 Camera Module Software Application Notes"; whether that automatic slowing, which keeps the full clock, removes the tinted lines, given that the clock mattered more than the gain; why the clock matters; freezing exposure and white balance; colour gains set by hand; changing the limits while a stream runs, over HTTP; how long the exposure needs to settle, in pictures; the live streams' rates and heap with the new defaults, which were not measured; tests for `arducam_set_tune()` and `arducam_get_status()` in `app_tests`. The H.264 stream of the mode `camera` does not say which brightness range its pictures use (the SPS has no VUI), so players take the camera's full-range pictures for the narrower television range and show them too bright; the raw stream needs `-vf setparams=range=full` in ffplay for the same reason. The frame source should say which range it delivers and `h264_ipcm` should write it into the stream. Also still to do: JPEG quality; sizes that are not 4:3; uncompressed pictures above 640 x 480, for which no clean clock was found; why the top data line is late on this board, and whether another unit behaves the same; a count of wrong bytes in JPEG pictures; why nearly every picture through the pipeline is a key picture (see [docs/measurements.md](docs/measurements.md#video)), now to be looked at again, because the wrong bytes of the old clock changed squares too; 320 x 240 through the pipeline, which was not tried; why the raw stream stays under 5 pictures a second whatever `video.fps` says; `cam_http.c` as a component with tests, if a second app needs it. The tests in `app_tests/main/test_arducam.c` are built but have not run on the board.
- Written on 30 December 2026 without a camera, and to be checked on the board before anything else here: an exposure of whole flickers (`cam.mains`), the board setting the exposure (`cam.expo`), the filter against grain (`cam.tnr`, component `tnr`), holding the white balance (`cam.wb hold`), and the white balance leaving out pictures whose brightness is still moving. The order of the checks is in [docs/video.md](docs/video.md#noise-flicker-and-exposure-written-not-yet-run-on-a-camera). Left out, with the reason:
  - JPEG keeps the full clock, the sensor's own flicker handling and no filter. Half the clock would cure the tinted rows there too and is estimated to cost 31 to 47 % of the 9.3 pictures a second; that is a decision for whoever uses the stream. `cam.mains 60` and `cam.slow 2` can be set for JPEG by hand.
  - The filter's strength is the weaker of two that were compared on a computer. `KEEP_Y` 2 to 3 in `components/tnr/tnr.c` gives less grain and trails twice as long. Choose with a camera.
  - The filter at 320 x 240: the last picture is 154 KB, more than the largest free block. Keeping only Y (77 KB), or the colour at half the size, would fit; neither was tried.
  - Removing the remaining tinted rows in software: keep four means of U and V for each row of the last picture (1080 bytes at 120 rows), and take a shift off a row when it is the same in all four parts and absent in the rows around it. It makes a wrong correction when a full-width colour edge moves slowly, and it is not known whether a tinted row also shifts Y. Measure that first.
  - The white balance still steers by the error in counts. Dividing the error by the brightness, so that a dim picture is not taken for balanced early, and separate thresholds for starting and stopping a move, were proposed; the present tracker was tuned on the board and makes no step on a still scene in its tests, so it stays until `cam_lab.py wbwrites` shows a reason.
  - The ArduChip can store several pictures for one start (register 0x01 holds the count minus one, in Arducam's own example for this board). The mean of 2 or 4 of them would lower the noise without a trail; it needs sums of 38 to 77 KB and that many times the reading time.
  - Registers 0x2D and 0x2E of the sensor: the application notes say their lines are added to the exposure, the datasheet says they lengthen VSYNC. Not used.
  - Exposures longer than 4 flickers (a quarter of the clock, the sensor's night mode): the quarter clock was tried and not kept, and why is not written down. That reason decides the longest exposure worth using.
- A second camera, an OV7670 on the parallel pins: `components/frame_src/camera/README.md` says what it must provide. At 320 x 240 it has to hand over 16-line strips from the I2S DMA buffers.
- `./run.sh camera_streamer wifi-set` stores the credentials but ends with `ERROR: timed out waiting for the board.`, because the app does not print the line the command waits for (`WIFI CONNECTED`). And when the network is not found at start-up, the app gives up instead of trying again.
- A second sink next to `stream_http`, for example one that writes the stream to a file.
- Viewers in a browser: Safari asks for byte ranges, which an endless stream cannot answer; Chrome plays the page at `/` only if its decoder accepts I_PCM. A page using Media Source Extensions would work in both.
- A slow viewer slows every viewer, because pictures go straight from the pipeline to each connection. A small queue per viewer (dropping to the next key picture when it overflows) would separate them.
- The stream over HTTPS (the kit's server can do TLS; about 28 KB of heap per viewer).
- The encoder `h264e` has not run on a board: its on-device tests, its time for a picture, the pipeline with it (pictures a second, heap, the video task's stack), `video-check` with the rule for compressed pictures, and a browser playing the stream are all to be tried. `camera_streamer` uses it by default (`video.codec`); `plain` is the way back. Left out of it, in the order of what they would gain: a search for motion (it needs the last picture twice, or a delay of some rows); the loop filter while the last picture is kept (the encoder would have to run it, a row behind); Intra 4x4 for key pictures with fine detail; a still cheaper skip for macroblocks that differ from the last picture only by what the quantiser rounded off (about 7,300 instructions each now, of which the samples' way into the macroblock and the differences take about half; to go lower without a guess, the encoder would need the source picture before as well); a rule for the quantiser that looks further than the last picture's size; several slices. Smaller gains in speed that a reader of the code measured on a computer and that are not taken: without the last picture, the sums of a macroblock while its samples are copied and the checksum over 32-bit words (18 to 35 % of a still macroblock), and rebuilding only the edges of an intra macroblock that the next ones read (5 to 6 %); with it, copying and comparing the luma in one pass (5 %). With the loop filter on and no last picture, a still macroblock beside one that keeps changing blurs slowly until the next key picture; sending it again now and then would stop that. A key picture's number alternates between two values, so a caller that drops a key picture after it was written must ask for two more.
- Changed squares are found with sums and a checksum per 16 x 16 square. With a real camera, tune `video.threshold` against sensor noise, and consider comparing 8 x 8 quarters.
- 320 x 240 from the computer needs 154 KB per frame over Wi-Fi; send the computer's frames as 4:2:0 (a third smaller) or let the frame server send only changed strips, if that size is to be tested without a camera.
- `tools/frame_server.py --source camera` (this computer's camera through ffmpeg's avfoundation input) is written but was not tried.
- The buffer for changed squares is 12 KB whatever the picture size: 30 squares, a tenth of a 320 x 240 picture, so that size falls back to key pictures often. Make it a setting, or size it from the picture and the heap that is free.
- A viewer that leaves while the frame source delivers nothing keeps its place until the next picture is written (only a failed write shows that it has gone). With 2 places, two such viewers lock out new ones until frames come again.
- Players were not tried by hand: the stream was checked with ffmpeg (recorded, decoded, compared). `ffplay`, VLC and the page at `/` in a browser still have to be looked at.

### HTTP/2, gRPC, protobuf

Left out so far, to stay small:

- nghttp2 keeps a 16 KB send buffer per connection whatever the app sends (`NGHTTP2_MAX_PAYLOADLEN` in `nghttp2_frame.h`, not a setting). A 4 KB buffer would save 12 KB of heap per connection; it needs a patch to nghttp2, or a request to its authors for an option.
- The table of received headers can grow to about 5 KB of heap per connection. Telling the server a smaller size (`SETTINGS_HEADER_TABLE_SIZE`) saves most of it, but the server must then announce the change in its next headers; nghttp2 ends the connection if it does not. Try it against common servers first.
- 4.5 KB of nghttp2's flash is a parser only a server uses (`sfparse.c`, for the `priority` header of requests). The linker cannot tell, because client and server share the calling code; cutting it needs a patch.
- HTTP/2: several requests at the same time on one connection; request bodies sent in pieces (`http2_client_request` needs the whole body); a retry when the server refused a request it had not started on (GOAWAY, REFUSED_STREAM); a background task that answers pings on an idle connection.
- gRPC: streaming calls; a deadline for the whole call (the timeout now applies to each network step, and reading the reply checks the deadline between steps); cancelling from another task; compressed messages; the binary status details some servers send (`grpc-status-details-bin`).
- Examples 09 and 10 trust the kit's test root through `net_tls_set_ca_pem()`. Use the root stored with `put-file` instead, and show them against a server on the internet too.
- No Espressif variant for HTTP/2 or gRPC (the variants are for comparison only).
- nanopb is built with the kit's compiler settings (`-Og`). Building it for size (`-Os`), as is done for nghttp2, has not been tried.

### WebSockets on one connection (`net_ws_h2`)

- HTTP requests on the same connection as the WebSockets. `net_http2` opens its own, so an app with both needs two TLS sessions.
- nghttp2 is large for this job: 16 KB of its heap is the fixed send buffer, and 63 KB of flash are mostly things the component does not use. It needs eight kinds of frames and one reply header (`:status`). A small writer and reader for just those should save about 16 KB of heap and most of that flash (an estimate).
- Reopening the connection and its WebSockets after a loss, and pings on an idle connection.
- The connection's lock goes to the tasks in the order in which they asked for it, but lends no priority as a mutex does. A task that holds it and is kept from running by busier tasks of higher priority holds up every task that waits for it ([docs/websocket-sharing.md](docs/websocket-sharing.md#what-keeps-the-websockets-apart)). A lock that keeps the order and lends priority too would need task priorities in `osal`.
- The board's server (`net_http_server`) speaks HTTP/1.1 only, so two boards cannot share a connection this way.

### Network tuning
- Raise TCP upload speed above the 1.8 to 3.4 Mbit/s measured with default settings: `TCP_SND_BUF`, `TCP_WND`, Wi-Fi TX buffer counts. Re-measure with `./run.sh integration`.
- Find the cause of the one-off 5 s stall in the live TCP echo test.
- IPv6.

## Nice-to-haves

- **Linux:** run `setup.sh` from start to end on a Linux machine, and the tests with a board. So far both were done on macOS only.
- **CI:** GitHub Actions builds every example and `app_tests` on each commit.
- **Docker / devcontainer** image for a no-install setup (flashing from Docker on macOS is awkward).
- **Core dump to flash:** save a crash for later inspection with `idf.py coredump-info`. The 64 KB `coredump` partition is already reserved; enable it in the config and add a `run.sh` command.
- **JTAG debugging** with an external probe (ESP-Prog). Not possible while the camera is attached (GPIO13/14 clash).
- **Wi-Fi provisioning over a setup access point** with a small web page, in addition to serial entry.
- **Second `osal` implementation** (e.g. Zephyr) to prove the layer is portable.
- **`run.sh` extras:** `./run.sh all build` to build every app, coloured pass/fail for `test`.
- **`analyze.sh` extras:** call-graph based worst-case stack depth per task; size budget check that fails the build above a limit.
- **Heap tracing** helper in `diag` to find leaks (ESP-IDF `heap_trace`).
