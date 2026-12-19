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
- `TCP_NODELAY` is set on every TCP connection. The protocols write a header and then a body, and Nagle's algorithm would hold the second write back for up to 200 ms. In return, each small write is its own packet, so write in pieces of sensible size.
- A closed TCP connection keeps about 100 bytes for twice `CONFIG_LWIP_TCP_MSL` (2 minutes by default) before it is freed.

## TLS (`net_tls`)

- The server's certificate must lead back to the root in `certs/root_ca.pem` (in `app_data`), be for the host connected to (name or IP address), and be inside its dates. There is no switch to skip a check.
- The clock must be set first (`net_time_sync()`, SNTP), or `net_tls_open()` refuses. `CONFIG_MBEDTLS_HAVE_TIME_DATE=y` is set for every app in `tools/sdkconfig.kit`, because ESP-IDF leaves the date check off.
- TLS 1.2 only, which is ESP-IDF's default.
- Handshakes take turns, one outgoing and one incoming at a time, because a handshake needs extra memory for a short while.
- A server on the board uses `certs/server.pem` and `certs/server.key`.
- **ALPN:** `net_tls_open_alpn(host, port, protocol, timeout)` and `net_conn_open_alpn()` fail if the server does not choose the protocol. mbedTLS keeps the protocol list in the configuration, and the client configuration is shared, so such a connection gets a configuration of its own (132 bytes) with the same checks and the shared root certificate.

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
- `CONFIG_MBEDTLS_DYNAMIC_BUFFER` frees buffers between records. On a heap without PSRAM, finding a free 16 KB block again can fail later. Combine it with a pool reserved at boot, through `CONFIG_MBEDTLS_CUSTOM_MEM_ALLOC`.
- An app with several TLS connections should share the configuration, the root certificates and the random number generator (as `net_tls` does), open the connections at boot before the heap is fragmented, and open rarely used ones only when needed.
- ECDSA P-256 with `ECDHE-ECDSA-AES128-GCM-SHA256` keeps certificates small, if the server offers it.

**Wi-Fi and lwIP.**

- `CONFIG_BT_ENABLED=n`.
- `CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM` 4 to 6, `CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM` 8 to 16, `CONFIG_ESP_WIFI_DYNAMIC_TX_BUFFER_NUM` 8 to 16.
- Switching off `CONFIG_ESP_WIFI_IRAM_OPT`, `CONFIG_ESP_WIFI_RX_IRAM_OPT` or TX AMPDU should free 10 to 20 KB at some cost in speed (an estimate).
- For faster uploads, raise the TCP send buffer and window (`TCP_SND_BUF`, `TCP_WND`) towards bandwidth times round-trip time.

**What to watch.** Log `heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT)` and `heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)` while a TLS connection is being made under load, and the stack headroom of each task. `diag_print()` shows the heap figures, and the stack headroom of every task if the app sets `CONFIG_FREERTOS_USE_TRACE_FACILITY=y`.

A module with PSRAM (ESP32-WROVER, ESP32-S3 N8R8) can hold the mbedTLS buffers there with `CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC`.
