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
- ESP32-S3 (N8R8) and ESP32-WROVER (PSRAM) board default files.
- The S3 can also run Espressif's software H.264 encoder, which compresses.

### Protecting stored secrets
- `app_data` is unencrypted: Wi-Fi password, keys and certificates can be read out of the flash chip.
- Options: ESP-IDF flash encryption (encrypts app and data partitions; enabling it burns eFuses and cannot be undone), or encrypting only the secret files with a key held in eFuse.

### Preloaded files
- Build a LittleFS image from a `data/` folder at build time and flash it with the app (`littlefs_create_partition_image` from the LittleFS component), e.g. to ship a root CA. Needs a host tool to build the image.

### Wi-Fi extras
- WPA2/WPA3-Enterprise (company networks with a login server and certificates).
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

Tests:

- Internet tests: a test that a site signed by another root is refused (the refusal is tested against the computer's bad certificates in the integration tests, not against a public site).
- Twice the computer lost a stretch of serial output during a run (once 64 bytes of 0xFF in place of text, once several seconds of lines including `SERVER TEST READY`, which made the server test time out). The heap check on the board passes. Cause not found; a rerun passes. Worth trying a lower rate than the flashing speed, another cable, or reading the result over the network.

Other work:

- Setup prompt: a command to remove a setting or a file (today a value can only be replaced), and files larger than 16 KB for `put` (it holds the whole file in memory until the CRC is checked).
- `08_http_server`: the page was checked with a script, not yet in a browser on a phone; a browser does not trust the test root, so `https://` shows a warning there.
- Trim the mbedTLS configuration (about 162 KB of flash now): only the cipher suites and curves in use, no TLS server unless the app serves HTTPS. Report the sizes before and after.
- TLS handshake takes 2.2 s (ECDHE-ECDSA P-256 in software). Try session resumption for reconnects, and measure RSA with the hardware accelerator.
- TLS 1.3, client certificates (mutual TLS) from `certs/client.pem` and `certs/client.key`. The names are defined in `storage.h`, and nothing uses them yet.
- Smaller TLS buffers when the server supports it (maximum fragment length; see [docs/networking.md](docs/networking.md#getting-more-memory-or-speed)).
- WebSocket: send from one task while another receives (needs a lock around sending and an answer to whether mbedTLS allows it); answer pings that arrive in the middle of a streamed send.
- HTTP server: request bodies sent with chunked encoding (now answered with 411); a limit on how long one client may hold a connection; passwords or client certificates.

### Video (`camera_streamer`)
- The camera driver: `components/frame_src/camera/` holds the place and a README with what it must provide. At 320 x 240 it has to hand over 16-line strips from the I2S DMA buffers.
- A second sink next to `stream_http`, for example one that writes the stream to a file.
- Viewers in a browser: Safari asks for byte ranges, which an endless stream cannot answer; Chrome plays the page at `/` only if its decoder accepts I_PCM. A page using Media Source Extensions would work in both.
- A slow viewer slows every viewer, because pictures go straight from the pipeline to each connection. A small queue per viewer (dropping to the next key picture when it overflows) would separate them.
- The stream over HTTPS (the kit's server can do TLS; about 28 KB of heap per viewer).
- Changed squares are found with sums and a checksum per 16 x 16 square. With a real camera, tune `video.threshold` against sensor noise, and consider comparing 8 x 8 quarters.
- 320 x 240 from the computer needs 154 KB per frame over Wi-Fi; send the computer's frames as 4:2:0 (a third smaller) or let the frame server send only changed strips, if that size is to be tested without a camera.
- `tools/frame_server.py --source camera` (this computer's camera through ffmpeg's avfoundation input) is written but was not tried.
- The buffer for changed squares is 12 KB whatever the picture size: 30 squares, a tenth of a 320 x 240 picture, so that size falls back to key pictures often. Make it a setting, or size it from the picture and the heap that is free.
- A viewer that leaves while the frame source delivers nothing keeps its place until the next picture is written (only a failed write shows that it has gone). With 2 places, two such viewers lock out new ones until frames come again.
- Players were not tried by hand: the stream was checked with ffmpeg (recorded, decoded, compared). `ffplay`, VLC and the page at `/` in a browser still have to be looked at.

### HTTP/2, gRPC, protobuf

Written and compiled in December 2026 without a board (status: [docs/testing.md](docs/testing.md#status-on-the-board)). Still to do on the board:

- Run `./run.sh app_tests test`: 4 protobuf tests are new (`test_nanopb.c`).
- Run `./run.sh integration`: 14 HTTP/2 and 9 gRPC tests are new (`test_net_http2_live.c`, `test_net_grpc_live.c`). They pass on the computer with stand-ins for the board's network layer; `net_tls_open_alpn` on mbedTLS has only been compiled.
- Run `09_http2`, `10_grpc` and `11_protobuf` on the board and replace the "expected output" in their READMEs, which comes from the computer.
- Write the measured figures into [docs/measurements.md](docs/measurements.md): heap per open HTTP/2 client (worked out as 23 KB), time to connect, time per gRPC call, speed of a 200 KB download and an 80 KB upload, stack headroom of the main task. The tests print all of these.
- Run `./setup.sh` from start to end on a machine without the kit. Its new steps (nghttp2, nanopb, `.tools/kit_env`) were run only by themselves, in a scratch folder.

Left out so far, to stay small:

- nghttp2 keeps a 16 KB send buffer per connection whatever the app sends (`NGHTTP2_MAX_PAYLOADLEN` in `nghttp2_frame.h`, not a setting). A 4 KB buffer would save 12 KB of heap per connection; it needs a patch to nghttp2, or a request to its authors for an option.
- The table of received headers can grow to about 5 KB of heap per connection. Telling the server a smaller size (`SETTINGS_HEADER_TABLE_SIZE`) saves most of it, but the server must then announce the change in its next headers; nghttp2 ends the connection if it does not. Try it against common servers first.
- 4.5 KB of nghttp2's flash is a parser only a server uses (`sfparse.c`, for the `priority` header of requests). The linker cannot tell, because client and server share the calling code; cutting it needs a patch.
- HTTP/2: several requests at the same time on one connection; request bodies sent in pieces (`http2_client_request` needs the whole body); a retry when the server refused a request it had not started on (GOAWAY, REFUSED_STREAM); a background task that answers pings on an idle connection.
- gRPC: streaming calls; a deadline for the whole call (the timeout now applies to each network step, and reading the reply checks the deadline between steps); cancelling from another task; compressed messages; the binary status details some servers send (`grpc-status-details-bin`).
- Examples 09 and 10 trust the kit's test root through `net_tls_set_ca_pem()`. Use the root stored with `put-file` instead, and show them against a server on the internet too.
- No Espressif variant for HTTP/2 or gRPC (the variants are for comparison only).
- nanopb is built with the kit's compiler settings (`-Og`). Building it for size (`-Os`), as is done for nghttp2, has not been tried.

### Network tuning
- Raise TCP upload speed above the 3 to 3.5 Mbit/s measured with default settings: `TCP_SND_BUF`, `TCP_WND`, Wi-Fi TX buffer counts. Re-measure with `./run.sh integration`.
- Find the cause of the one-off 5 s stall in the live TCP echo test.
- IPv6.

## Nice-to-haves

- **CI:** GitHub Actions builds every example and `app_tests` on each commit.
- **Docker / devcontainer** image for a no-install setup (flashing from Docker on macOS is awkward).
- **Core dump to flash:** save a crash for later inspection with `idf.py coredump-info`. The 64 KB `coredump` partition is already reserved; enable it in the config and add a `run.sh` command.
- **JTAG debugging** with an external probe (ESP-Prog). Not possible while the camera is attached (GPIO13/14 clash).
- **Wi-Fi provisioning over a setup access point** with a small web page, in addition to serial entry.
- **Second `osal` implementation** (e.g. Zephyr) to prove the layer is portable.
- **`run.sh` extras:** `./run.sh all build` to build every app, coloured pass/fail for `test`.
- **`analyze.sh` extras:** call-graph based worst-case stack depth per task; size budget check that fails the build above a limit.
- **Heap tracing** helper in `diag` to find leaks (ESP-IDF `heap_trace`).
