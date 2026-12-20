# Networking: behaviour and limits

How each network component behaves, and the reasons. The headers in `components/*/include/` describe every call. Figures are in [measurements.md](measurements.md).

## Wi-Fi (`net_wifi`)

- WPA2-Personal and WPA3-Personal are accepted. Open networks, WEP and WPA1 are refused (`threshold.authmode = WIFI_AUTH_WPA2_PSK`).
- The component reconnects in the background, waiting 1 to 30 seconds between attempts, and reports failures in plain words.
- The driver keeps nothing in NVS except calibration (`WIFI_STORAGE_RAM`). Credentials are in `app_data`.
- **MAC address:** the default mode is `private`: a random address, made once and stored in the setting `wifi.mac.private`, so the factory address is not shown to the network. Other modes, through `net_wifi_set_mac_mode()`: `random` (new at each start), `factory`, or an explicit address. The mode is stored in the setting `wifi.mac`.

## Setup prompt (`net_provision`)

Apps that call `net_provision_serial(3000)` offer a prompt on the serial line at boot: `wifi`, `set KEY VALUE`, `mac MODE`, `put NAME SIZE CRC`. `tools/board_setup.py` operates it, and `run.sh` wraps that as `wifi-set`, `set`, `set-host` and `put-file`.

- `set-host` stores this computer's address as `echo.host` and `test.host`.
- `put-file LOCAL NAME` copies a file of up to 16 KB, for example a certificate. It is sent as lines of hex digits, checked with a CRC-32, written in one step and not echoed.
- The prompt has no command to remove a setting or a file.

## TCP and UDP (`net_socket`)

- Every call has a timeout. IPv4 only.
- Buffer sizes such as `HTTP_BUFFER_SIZE`, `WS_TX_BUFFER` and `WS_H2_RX_BUFFER` are in the headers of the components. A `#define` in an app does not reach them. To change one for an app, add this line to its `CMakeLists.txt`, before `project(...)`: `idf_build_set_property(COMPILE_DEFINITIONS "WS_H2_RX_BUFFER=8192" APPEND)`.
- `TCP_NODELAY` is set on every TCP connection. The protocols write a header and then a body, and Nagle's algorithm would hold the second write back for up to 200 ms. In return, each small write is its own packet, so write in pieces of sensible size.
- A closed TCP connection keeps about 100 bytes for twice `CONFIG_LWIP_TCP_MSL` (2 minutes by default) before it is freed.
- **Read often when many small messages can arrive.** lwIP keeps at most 6 unread packets for each TCP socket, however small they are (`CONFIG_LWIP_TCP_RECVMBOX_SIZE`). It drops further ones, and the sender sends them again after a pause. Nothing is lost, but the data comes late: in a test on the board with 512-byte packets, both ends on loopback, such pauses lasted up to 3.5 s (with ESP-IDF v6.0). With 32 in place of 6 there were none. An app can set that in its `sdkconfig.defaults`. Each place costs 4 bytes for each socket, and each unread packet holds one of the Wi-Fi driver's receive buffers, of which there are 32 by default for all connections together. `net_ws_h2` is hardly affected, because a task of its own receives all the time.

## TLS (`net_tls`)

- The server's certificate must lead back to the root in `certs/root_ca.pem` (in `app_data`), be for the host connected to (name or IP address), and be inside its dates. There is no switch to skip a check.
- The clock must be set first (`net_time_sync()`, SNTP), or `net_tls_open()` refuses. `CONFIG_MBEDTLS_HAVE_TIME_DATE=y` is set for every app in `tools/sdkconfig.kit`, because ESP-IDF leaves the date check off.
- TLS 1.2 only, which is ESP-IDF's default.
- Handshakes take turns, one outgoing and one incoming at a time, because a handshake needs extra memory for a short while.
- Opening a connection to a computer on the same network takes 1.4 to 1.7 seconds, nearly all of it computation. The chip runs at 160 MHz by default. With `CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_240=y` in the app's `sdkconfig.defaults` it took 1.2 to 1.5 s where the default speed gave 1.7 to 2.2 s, and all integration tests passed at that speed too (tried with ESP-IDF v6.0). The chip then draws more current.
- The header of a TLS record is handed to mbedTLS whole or not at all. With `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y`, the v6.0 releases of ESP-IDF read the five bytes into a local array; if only some have arrived on a non-blocking socket, they are lost and the connection breaks. Without this guard, every connection of the split-record test failed on the board (19 December 2026).
- A record that arrives damaged ends its connection and nothing else. The record's checksum shows the damage, the call fails with `TLS receive failed (-0x7180)`, and the next connection works as usual. A live test sends such a record.
- A server on the board uses `certs/server.pem` and `certs/server.key`.
- **ALPN:** `net_tls_open_alpn(host, port, protocol, timeout)` and `net_conn_open_alpn()` fail if the server does not choose the protocol. mbedTLS keeps the protocol list in the configuration, and the client configuration is shared, so such a connection gets a configuration of its own (132 bytes) with the same checks and the shared root certificate. Servers refuse in two ways: some go on without a protocol, others, such as nginx, break off the handshake with a TLS alert. Both are reported as `the server does not speak h2 on this port`.

## HTTP/1.1 client (`net_http`)

- `http_client_head()` gives the reply's status line and headers as received. They stay in the client's buffer until the next request; the limit is 2048 bytes.
- A `User-Agent` line among a request's extra headers replaces the client's own.
- Redirects are not followed, and a request body needs a known length.

## HTTP and WebSocket server (`net_http_server`)

- Each connection is a task: 4096 bytes of stack for plain connections, 6144 for TLS.
- `HTTP_LENGTH_UNTIL_CLOSE` as the length in `http_reply_begin()` sends the body as it is and ends it by closing the connection (no chunk framing, `Connection: close`). The live video stream uses it.

## HTTP/2 client (`net_http2`)

- The calls mirror `net_http.h` with the prefix `http2_` and use its `http_request_t`, `http_response_t` and `http_parse_url()`, so `net_http` is a public requirement.
- `https://` is TLS with ALPN `h2`. `http://` is HTTP/2 from the first byte ("prior knowledge"); there is no upgrade from HTTP/1.1.
- One request at a time on a connection. Server push is refused. The request body is in one piece. Redirects are not followed.
- Opening waits for the server's SETTINGS frame, so a server without HTTP/2 fails at that point with "the server does not speak HTTP/2 on this port".
- Pieces of the reply body are handed out straight from a 2 KB receive buffer; nghttp2 is paused at each piece. Small frames are gathered into one send (512-byte buffer), so a request is one packet.
- Reply headers (1024 bytes) and trailers (384 bytes) are kept for each client. What does not fit is dropped.
- A read timeout cancels the request (RST_STREAM) and keeps the connection. After a failed send, a GOAWAY frame or a closed connection, the next request makes a new connection. Requests are not retried.
- There is no background task: pings are answered only inside calls.
- If the reply starts before the request body is out, the rest of the body is not sent.
- `http2_client_exchange()` takes explicit header pairs and adds none. `net_grpc` uses it.

## Several WebSockets on one connection (`net_ws_h2`)

[websocket-sharing.md](websocket-sharing.md) explains when to use it and what the server needs. In short:

- `ws_connect()` in `net_ws` is HTTP/1.1: one TCP connection for each WebSocket, with any server. `net_ws_h2` opens one HTTP/2 connection and carries each WebSocket in a stream (RFC 8441). A server without that is refused when the connection is opened, with the reason in `net_last_error()`.
- The WebSockets are ordinary `ws_t` objects, made with `ws_attach()`, so all functions of `net_ws.h` work on them.
- Each connection has a task, `ws_h2`, with 4 KB of stack and priority 6. It receives for all WebSockets and answers the server's HTTP/2 pings. Different WebSockets may be used from different tasks.
- Each WebSocket has a receive buffer of 4096 bytes (`WS_H2_RX_BUFFER`), which is also what the server may send ahead. One that is not read does not stop the others.
- A send that the server does not take within the timeout resets that WebSocket only. A failure on the TCP connection ends all of them, and so does a network that takes nothing at all for that long.
- One lock guards the connection, and no task holds it while it waits for the network. Two calls of `net_conn` were added for this. `net_conn_send_some()` sends as much as the network takes now and returns how much that was. `net_conn_wait()` waits until there is something to receive, room to send, or either of them, and may run while other tasks use the connection. TCP sockets have the same two: `net_tcp_send_some()` and `net_wait()`.
- Tasks get the lock in the order in which they asked for it, whatever their priority. Unlike a mutex, it lends no priority to the task that holds it, so give the tasks that share a connection priorities that let each of them run ([why](websocket-sharing.md#what-keeps-the-websockets-apart)).

## gRPC client (`net_grpc`)

- Unary calls only: `grpc_open(url, timeout_ms)`, `grpc_set_metadata()`, `grpc_call(ch, "/pkg.Service/Method", req_fields, &req, reply_fields, &reply, &status)`, `grpc_status_name()`, `grpc_close()`.
- The request is encoded into one heap block (5 bytes plus the message) for the time of the call. The reply is decoded as it arrives, through a nanopb input stream on top of `http2_client_read()`, without a copy of the message. nanopb must therefore not be built with `PB_BUFFER_ONLY`.
- Sent headers: `te: trailers`, `content-type: application/grpc`, `grpc-timeout` (the channel's timeout), `user-agent`, and the metadata.
- The status comes from the trailers, or from the headers when the server sent no body. `grpc-message` is percent-decoded.
- Without `grpc-status` the HTTP status is mapped: 404 is UNIMPLEMENTED; 401 is UNAUTHENTICATED; 403 is PERMISSION_DENIED; 429, 502, 503 and 504 are UNAVAILABLE; 400 is INTERNAL; anything else is UNKNOWN.
- The client's own codes are UNAVAILABLE (connection), DEADLINE_EXCEEDED (time) and INTERNAL (the reply is undecodable, compressed, missing, or more than one message). The server's status wins over a local finding.
- No streaming, compression, retries or keep-alive.

## Protobuf (`nanopb`)

Messages come from `.proto` files through `kit_proto()`; see [architecture.md](architecture.md#protobuf) and `examples/11_protobuf`. Two Kconfig switches, both off, make nanopb smaller: `NANOPB_NO_ERRMSG` and `NANOPB_WITHOUT_64BIT`.

By hand: `./run.sh <app> proto` (generate only), `./run.sh <app> proto FILE.proto` (any file, result next to it), `./run.sh <app> proto-decode FILE.proto MESSAGE HEX`.

## Getting more memory or speed

These are starting points for apps that need them. Unless [measurements.md](measurements.md) has a figure, they have not been tried in this kit.

**TLS buffers.** With mbedTLS, each connection holds a receive buffer of 16 KB, a send buffer and 2 to 3 KB of context.

- The receive buffer can be smaller only if the server agrees to the "maximum fragment length" extension, because a server may otherwise send records of 16 KB. `mbedtls_ssl_conf_max_frag_len()` asks for it, with `CONFIG_MBEDTLS_SSL_MAX_FRAGMENT_LENGTH=y`. If every server an app talks to agrees to 4096 bytes, about 12 KB for each connection can be saved.
- `CONFIG_MBEDTLS_ASYMMETRIC_CONTENT_LEN` sets the receive and send sizes separately (`CONFIG_MBEDTLS_SSL_IN_CONTENT_LEN`, `CONFIG_MBEDTLS_SSL_OUT_CONTENT_LEN`), for example 16384 and 4096.
- **`CONFIG_MBEDTLS_DYNAMIC_BUFFER=y` is the first thing to try.** A connection then has buffers only while a record is sent or received. In the tests an open connection took about 3 KB of heap in place of 24 to 25 KB, and six busy connections passed every round, which they do not with the default settings ([measurements.md](measurements.md#many-tls-connections-at-once)). The line is in `tools/sdkconfig.many_tls`. What to know about it:
  - Memory must be free at the right moment: 4.4 KB in one piece for each send, and a piece as large as the record when one arrives (up to 16.7 KB, if the server sends such records). If it is not, that connection is lost. So keep an eye on the largest free block, and expect to reconnect. A pool of such blocks reserved at boot, through `CONFIG_MBEDTLS_CUSTOM_MEM_ALLOC`, would remove that risk; it has not been tried.
  - **Use it with `net_tls` only.** In ESP-IDF v6.0.3, which the kit uses, the option has a security hole: the receive buffer is made for one record, mbedTLS may read a second, larger one into it, and that one is then written over other memory. Anyone who can change what arrives can do this, before the certificate is checked. The hole was in v6.0 already, and v6.1.1 and v5.5.7 have it too; the newer mbedTLS that comes with v6.0.3 does not change it, because the code in question is Espressif's. Espressif has corrected it in v6.2-beta1, which is a pre-release. `net_tls` refuses such a record (`net_tls_dynamic.c`), and two live tests check that. Code that calls mbedTLS itself, and Espressif's `esp_http_client`, have no such protection.
  - **The build checks that nothing else opens TLS sessions.** With the option on, every app that includes `tools/kit.cmake` is checked right after linking: `tools/tls_users.py` reads the app's map file, and the build stops if any code other than `net_tls` opens TLS sessions. The details are [below](#the-build-check-for-dynamic-tls-buffers).
  - Two kinds of server are refused for the same reason, with `a TLS record does not fit its buffer (CONFIG_MBEDTLS_DYNAMIC_BUFFER)`: one that sends a handshake message in several records, and one that sends a warning directly before a longer record. TLS allows both, but they are rare. Without the option both can be reached.
  - **The send side is corrected by a patch to ESP-IDF.** Between sends, ESP-IDF keeps a send buffer of 37 bytes, and mbedTLS writes its alerts into it, the error messages to the other side: 39 bytes with GCM and up to 93 with CBC, so past the end of the heap block. v6.0 to v6.0.3, v6.1.1 and v6.2-beta1 have this fault. `tools/patches/esp-idf-mbedtls-dynamic-send-buffer.patch` makes the buffer 93 bytes long, which costs 56 bytes of heap for each open TLS connection. `setup.sh` applies it to `esp-idf/`, and `./setup.sh apply-patch` does only that, also to another ESP-IDF if `IDF_PATH` is set. A build with the option stops at once if the patch is missing.
  - `./run.sh integration stress` builds with heap poisoning (`tools/sdkconfig.heap_check`), so one byte written past a TLS buffer stops that run with `CORRUPT HEAP`.
- A TLS failure for want of memory is reported as `out of memory`, also when mbedTLS itself gives another reason, such as a certificate that it does not trust. `net_tls` counts the allocations of mbedTLS that fail.
- An app with several TLS connections should share the configuration, the root certificates and the random number generator (as `net_tls` does), open the connections at boot before the heap is fragmented, and open rarely used ones only when needed.
- ECDSA P-256 with `ECDHE-ECDSA-AES128-GCM-SHA256` keeps certificates small, if the server offers it.

**Wi-Fi and lwIP.**

- `CONFIG_BT_ENABLED=n`.
- `CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM` 4 to 6, `CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM` 8 to 16, `CONFIG_ESP_WIFI_DYNAMIC_TX_BUFFER_NUM` 8 to 16. These bound what a busy network can take from the heap: by default up to 32 packets of 1.6 KB in each direction, and what each TCP connection holds on top. With many busy connections that can be all of it.
- Switching off `CONFIG_ESP_WIFI_IRAM_OPT`, `CONFIG_ESP_WIFI_RX_IRAM_OPT` or TX AMPDU should free 10 to 20 KB at some cost in speed (an estimate).
- For faster uploads, raise the TCP send buffer and window (`TCP_SND_BUF`, `TCP_WND`) towards bandwidth times round-trip time.

**What to watch.** Log `heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT)` and `heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)` while a TLS connection is being made under load, and the stack headroom of each task. `diag_print()` shows the heap figures, and the stack headroom of every task if the app sets `CONFIG_FREERTOS_USE_TRACE_FACILITY=y`.

A module with PSRAM (ESP32-WROVER, ESP32-S3 N8R8) can hold the mbedTLS buffers there with `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC`.

### The build check for dynamic TLS buffers

With `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y`, only `net_tls` may open TLS sessions, because only `net_tls` guards against the fault on the option's receive side. (The send side is corrected in ESP-IDF itself by the kit's patch; a build with the option stops when CMake reads the project if the patch is missing, and says to run `./setup.sh apply-patch`.) The build makes sure of it (`tools/kit_tls_check.cmake`). Right after linking, `tools/tls_users.py` reads the app's map file and looks for code that opens TLS sessions. If it finds any outside `net_tls`, the build stops:

```
ERROR: TLS check failed for build/<app>.map:
code other than the kit's net_tls opens TLS sessions.
```

Below that are the object files in question, what brought each of them into the firmware, and the two ways out. The `.elf` and `.bin` files are deleted, so there is nothing to flash.

What stops a build:

- Espressif's esp-tls, and so everything on top of it: `esp_http_client`, `esp_https_server`, `esp_websocket_client`, MQTT, and the kit's Espressif variants (`tools/sdkconfig.espressif`).
- An app's own calls of `mbedtls_ssl_setup()`.
- Enterprise Wi-Fi, which an app switches on with `esp_wifi_sta_enterprise_enable()`.

The two ways out:

- Switch the option off: take the line out of the app's `sdkconfig.defaults` and run `./run.sh <app> clean`. An open TLS connection then takes about 20 KB more heap.
- Keep the option and open TLS connections through the kit only: `net_tls`, or `net_http`, `net_ws`, `net_http_server`, `net_http2`, `net_grpc` and `net_ws_h2` on top of it, and not the Espressif variants of these.

There is no switch to skip the check. Without the option nothing is added to the build.

What the check can and cannot tell:

- It counts code that is linked, also when that code never runs. So it may stop a build that would have done no harm.
- It goes by the names of libraries and object files.
- It does not see a library that comes ready built with a TLS stack of its own.
- It applies only to apps that include `tools/kit.cmake`.

By hand: `tools/tls_users.py build/<app>.map`. The exit code is 0 when only `net_tls` opens TLS sessions, 1 when other code does, and 2 when the map file could not be read as expected; a build stops in that case too. `./run.sh integration tls-check` tests the check itself and needs no board ([testing.md](testing.md#the-build-check-for-dynamic-tls-buffers)).
