# Several WebSockets on one TCP connection

A WebSocket normally has a TCP connection to itself. This page explains when several WebSockets can share one, how the component `net_ws_h2` does it, what the server needs, and what it costs. The example is [13_ws_h2](../examples/13_ws_h2).

## Why it is not the normal case

A WebSocket starts as an HTTP/1.1 request for one path, such as `/chat`. When the server agrees, the whole TCP connection becomes that WebSocket until it ends (RFC 6455). The path cannot change later, and nothing in a WebSocket message says which endpoint it belongs to. So three endpoints take three TCP connections, and with `wss://` three TLS sessions, also when all of them are on one server.

There are three ways to deal with that:

| | Server | On the board |
|---|---|---|
| **A. A connection for each WebSocket** | any WebSocket server | `ws_connect()` from `net_ws.h` |
| **B. WebSockets over HTTP/2** (RFC 8441) | must support it, or stand behind a proxy that does | `ws_h2_open()` and `ws_h2_connect()` from `net_ws_h2.h` |
| **C. Your own channels in one WebSocket** | you write both ends | your code on top of `net_ws.h` |

`ws_connect()` does not use HTTP/2 and works with every WebSocket server. `net_ws_h2` is an addition for servers that offer more.

## Which one to choose

- **To save memory, do not share; change a setting.** With `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y` an open `wss://` connection takes 2.6 KB of heap and not 24.6 KB, because its buffers exist only while data moves. Connections of their own then take less memory than a shared one, with any server and no further code. The line is in `tools/sdkconfig.many_tls`; [networking.md](networking.md#getting-more-memory-or-speed) says what it asks for in return.
- **Share a connection (B)** when the server supports it and one of these matters:
  - *Opening must be quick or happens often.* A further WebSocket on an open connection takes 13 to 20 ms as a rule. A new connection takes 1.5 to 2 seconds, most of it the computation of the TLS handshake.
  - *The number of connections is limited:* by the server, by a mobile network or router in between, or by the sockets on the board (10 by default).
  - *The app uses HTTP/2 or gRPC already.* B then adds about 5 KB of flash, because nghttp2 is in the firmware anyway. Otherwise it adds about 74 KB.
- **Do not share** when one WebSocket carries a lot of data and another must be quick over a weak network. A lost packet holds up both, see [below](#what-keeps-the-websockets-apart).
- **C** is for a server you write yourself that has no HTTP/2, when the number of connections is limited.

## How B works

```
  task 1             task 2             task 3          your code
 ws_send_*()        ws_recv()          ws_recv()        net_ws.h
     |                  |                  |
   ws_t               ws_t               ws_t           WebSocket frames, masking, pings   (net_ws)
     |                  |                  |
  stream 1           stream 3           stream 5        receive buffer and flow control    (net_ws_h2)
     \__________________|__________________/
                        |
                 nghttp2 session                        HTTP/2 frames, header compression
                        |
                    net_conn                            one TLS session, one TCP connection
                        ^
                task "ws_h2" receives for all
```

On the wire:

1. **TLS handshake.** The board offers the protocol `h2` (ALPN), and the server must choose it.
2. **Settings.** Both sides send a SETTINGS frame. The server's must contain `SETTINGS_ENABLE_CONNECT_PROTOCOL = 1`; that is how it says that it carries WebSockets. The board's says how much the server may send ahead on each stream, which is the size of the receive buffer (`WS_H2_RX_BUFFER`, 4096 bytes).
3. **Each WebSocket is a request on a new stream:** `:method: CONNECT`, `:protocol: websocket`, then scheme, host, path and `sec-websocket-version: 13`. The headers `Upgrade`, `Connection` and `Sec-WebSocket-Key` of HTTP/1.1 are not used. The server accepts with status 200, not 101.
4. **From then on,** DATA frames of that stream carry the same bytes that a TCP connection would carry: WebSocket frames, masked in the direction to the server.
5. **The end:** first the usual goodbye of WebSocket, then each side ends its half of the stream. The other streams go on. RST_STREAM ends a stream at once, as a reset does for a TCP connection.

## Using it

```c
ws_h2_t *h2 = ws_h2_open("wss://example.com", 10000);       /* one TLS handshake */
ws_t *chat   = ws_h2_connect(h2, "/chat", NULL);
ws_t *alerts = ws_h2_connect(h2, "/alerts", "Authorization: Bearer ...\r\n");
```

After that, the `ws_t` is used with the functions of `net_ws.h`, like any other. As everywhere in the kit, `wss://` needs the root certificate on the board and the clock set ([networking.md](networking.md#tls-net_tls)).

**Tasks.** There are two ways, and they can be mixed:

- *A task for each WebSocket.* Each calls `ws_send_*()` and `ws_recv()` on its own `ws_t`. As with `net_ws`, a single `ws_t` belongs to one task at a time. Give the tasks priorities that let each of them run; the reason is [below](#what-keeps-the-websockets-apart).
- *One task for several.* `ws_h2_wait()` takes a list of WebSockets and returns true when one of them has something. Then call `ws_recv()` on each with a timeout of 0. This saves the stacks of the other tasks. The list must not contain WebSockets that other tasks use:

  ```c
  int open = count;
  while (open > 0) {
      if (!ws_h2_wait(h2, ws, count, 1000)) {
          continue;                         /* a second without anything: time for other work */
      }
      for (int i = 0; i < count; i++) {
          int n = WS_TIMEOUT;
          while (ws[i] != NULL && (n = ws_recv(ws[i], buf, sizeof(buf), &msg, 0)) >= 0) {
              handle(i, buf, n, &msg);
          }
          if (n == WS_CLOSED || n == WS_ERROR) {
              ws_close(ws[i]);
              ws[i] = NULL;
              open--;
          }
      }
  }
  ```

  When the connection is lost, `ws_h2_wait()` returns true at once, and every `ws_recv()` gives what had still arrived and then the end. So this loop ends as well.

**When the connection is lost,** every WebSocket on it reports `WS_CLOSED` or `WS_ERROR`, and `ws_h2_is_open()` returns false. Close them all, close the connection, and open everything again:

```c
for (int i = 0; i < count; i++) { ws_close(ws[i]); }
ws_h2_close(h2);        /* refuses while one of its WebSockets is still open */
```

**When the server may or may not support it,** try B and fall back to A. Sending, receiving and closing stay the same; only `ws_h2_wait()` needs the shared connection. The failed attempt costs a TLS handshake each time, so an app should remember the answer. `examples/13_ws_h2` shows the fallback:

```c
h2 = ws_h2_open("wss://example.com", 10000);                /* NULL: not offered, see net_last_error() */
ws = (h2 != NULL) ? ws_h2_connect(h2, "/chat", NULL)
                  : ws_connect("wss://example.com/chat", NULL, 10000);
```

Without a shared connection, give `ws_recv()` a short timeout in place of the call of `ws_h2_wait()`.

## What keeps the WebSockets apart

- **A WebSocket that is not read does not stop the others.** The server may send 4096 bytes on each stream and then needs permission for more. The board gives it when the app has read half the buffer. For the connection as a whole, permission is renewed at once.
- **A server that stops reading one WebSocket** stops the sender on that one. `ws_send_*()` waits, up to the timeout given to `ws_h2_open()`, and after that the WebSocket is reset. The others go on if the server gives the connection as a whole more room than one stream can fill. That is up to the server: one that does not holds up all of them.
- **A long message does not hold up short ones.** `net_ws` hands a message over in pieces of 1 KB, and the pieces of all WebSockets go out in the order in which they came.
- **One lock** guards the connection, but nobody holds it while waiting for the network. When the network takes no more, one task waits until it does, for all of them. The others can read meanwhile what has arrived.
- **Tasks get the lock in the order in which they asked for it,** whatever their priority. A FreeRTOS mutex goes to the waiting task with the highest priority, and the lock was two mutexes at first. On the board, a task of priority 1 next to two tasks of priority 3 and 4 that sent all the time then waited up to 1.3 s for a lock that nobody held for longer than 12 ms. Now the lock is handed straight to the task that has waited longest. In seven runs on the board, the longest that a short message and its echo took while two other tasks sent all the time was 69 to 90 ms in six runs and 595 ms in one (the test allows 1 s), and `ws_recv()` with a timeout of 0 took 46 to 70 ms at most. Up to 8 tasks wait in line; if there are more, the others try again every millisecond and can be passed.
- **The lock lends no priority.** A mutex lends the task that holds it the priority of the tasks that wait for it; this lock does not. A task that holds it and is kept from running, because tasks of higher priority are busy with other work, holds up every task that waits for the lock, the receiving task too. The lock is held for moments only and never across a wait, but a task that does not get the processor does not give it back. So the tasks that share a connection should have priorities that let each of them run. In a run of the same code on FreeRTOS on the computer, with one core, a task of priority 6 waited 2 s for the lock while a task of priority 3 computed for 2 s and the holder had priority 1; with a mutex it waited 40 ms. On the board that takes both cores busy with other work. More than eight tasks waiting on one connection at the same moment are not served in order: the ones beyond eight try again at the next tick.
- **What they do share is the TCP connection.** If a packet is lost, everything behind it waits until it has been sent again, on all WebSockets. What a large sender has already handed to TCP (up to 5.7 KB, the size of its send buffer) goes out before a short message that comes later. For a stream with a lot of data next to one that must be quick over a weak network, two connections are better.
- **If the network takes nothing at all** for the timeout given to `ws_h2_open()`, the connection counts as lost, for all of them.

## What the server needs

The server, or the proxy in front of it, must accept HTTP/2 and announce RFC 8441. To find out whether it does, ask with `nghttp` (from nghttp2; `brew install nghttp2`):

```bash
nghttp -nv https://example.com/ | grep -i CONNECT_PROTOCOL
```

A server that offers it answers with the value 1. No line, or the value 0, means no:

```
[SETTINGS_ENABLE_CONNECT_PROTOCOL(0x08):1]
```

| Server | WebSockets over HTTP/2 | Passes them on to an HTTP/1.1 server behind it |
|---|---|---|
| [nghttpx](https://nghttp2.org/documentation/nghttpx-howto.html) | since 1.34, on by default | yes |
| [HAProxy](https://docs.haproxy.org/3.5/configuration.html#h2-workaround-bogus-websocket-clients) | since 2.4, on by default | yes |
| [Apache httpd](https://httpd.apache.org/docs/2.4/mod/mod_http2.html#h2websockets) | since 2.4.58 with `H2WebSockets on`, not on Windows | yes, with `ProxyPass ... upgrade=websocket` |
| [Envoy](https://www.envoyproxy.io/docs/envoy/v1.40.0/intro/arch_overview/http/upgrades) | with `allow_connect: true` and an upgrade entry for `websocket` | up to 1.40.2 without the header `Sec-WebSocket-Key`, which strict servers refuse ([correction](https://github.com/envoyproxy/envoy/pull/46959)) |
| [Caddy](https://github.com/caddyserver/caddy/issues/7309#issuecomment-3411954788) | since 2.9 with the environment variable `GODEBUG=http2xconnect=1` | yes |
| [Hypercorn](https://github.com/pgjones/hypercorn/blob/0.18.0/CHANGELOG.rst) (Python) | since 0.5, on by default | it runs the application itself |
| [Node.js](https://nodejs.org/api/http2.html), module `http2` | with `enableConnectProtocol: true`; the program answers the CONNECT requests itself | up to the program |
| Go, [`net/http`](https://github.com/golang/go/commit/e29e952656742101da216fb8ed8e494eee7abe29) | since 1.24 with `GODEBUG=http2xconnect=1`; the handler does the rest | not with `httputil.ReverseProxy` |
| nginx | no; there is [a proposal](https://github.com/nginx/nginx/pull/1683) | |
| [Traefik](https://github.com/traefik/traefik/blob/v3.8.3/pkg/server/server_entrypoint_tcp.go) | no (3.8.3) | |

The table comes from the documentation and source code of these projects, as of December 2026. Three servers were tried with this component: Hypercorn 0.18 and the kit's own `tools/h2_server.py` from the board with TLS, and nghttpx 1.47 from a build of the component for the computer, without TLS.

### A server that does not support it

A proxy can translate. It accepts WebSockets over HTTP/2 from the board and opens an ordinary HTTP/1.1 WebSocket to the server for each, so the server needs no change. For example with nghttpx:

```bash
nghttpx -f'0.0.0.0,443' -b'server.internal,8080' proxy.key proxy.pem
```

The board then connects to the proxy, so the proxy's certificate must be for the name the board uses, from a root the board trusts. The proxy sees the messages in the clear.

## What it costs

Measured on the DevKit V1 with `wss://` on 19 December 2026, with ESP-IDF v6.0.3 unless a line says otherwise. "Default" is the kit's default configuration, "dynamic" is the same with `CONFIG_MBEDTLS_DYNAMIC_BUFFER=y`. Ranges are from the 5 runs of `./run.sh integration` on that day (default) and the 2 runs of `./run.sh integration stress` (dynamic). Figures marked **(v6.0)** are from 18 and 19 December with ESP-IDF v6.0 and were not measured again.

| Heap | Default | Dynamic |
|---|---|---|
| A: each connection with `ws_connect()` | 24.6 KB | 2.6 KB |
| B: the shared connection | 50.9 to 52.7 KB; 51.1 KB in the last run | 29.1 to 29.4 KB |
| B: each WebSocket on it | 5.7 to 6.2 KB | 5.7 to 6.2 KB |
| 3 WebSockets, A / B | 74 / 69 KB | 8 / 47 KB |
| 6 WebSockets, A / B | 147 / 87 KB | 16 / 65 KB |

The last two lines are worked out from the ones above, with 51.1 and 29.3 KB for the connection and 6 KB for each WebSocket. Without TLS the shared connection takes 28.1 to 29.9 KB, and 29.8 KB in the last run. With dynamic buffers, data on its way takes memory on top for a moment: 4.4 KB for each send, whatever its length, and for receiving as much as the record, up to 16.7 KB.

Where the 51 KB go **(v6.0)**, worked out before the lock of the connection had its eight queues, which take about 0.8 KB: 23 KB for the TCP and TLS connection, 19 KB for nghttp2, 4 KB for the stack of the receiving task, and 2.5 KB for `net_ws_h2` itself, 2 KB of it the read buffer. The remaining 2 to 3 KB were not traced. 16 KB of nghttp2's part is a send buffer whose size it does not let the program choose. [LATER.md](../LATER.md) has a note on that.

| | A | B |
|---|---|---|
| Time to open the first | 1.4 to 1.7 s for TCP and TLS in the tests; 2.2 s in all in `07_websocket` | 1.5 to 1.8 s for the connection; 2.0 s for the connection and three WebSockets in `13_ws_h2` |
| Time to open each further one | as for the first | 13 to 20 ms: three in 38 to 61 ms. In two of the seven runs the three took 0.6 to 0.7 s over TLS |
| 200 KB there and back on one WebSocket, without TLS | 1.0 to 3.4 s (middle run 1.2 s) | 1.8 to 1.9 s (4 runs) |
| Each of 3 WebSockets in the stress test (20 s, next to 3 busy HTTPS connections, dynamic buffers) | 440 to 473 KB each way | 130 to 146 KB each way |
| Flash, in addition to `net_ws` | none | about 74 KB: nghttp2 63.8 and `net_ws_h2` 4.9 in the build of `13_ws_h2`, ALPN 0.4 and error texts 5 **(v6.0)**; or about 5 KB if nghttp2 is there already |

A single WebSocket is slower on B when the network is good: A took 1.0 to 1.2 s in three of the five runs and 2.5 and 3.4 s in the two others, while B took 1.8 to 1.9 s in each of the four runs that reported it. The size of its receive buffer is not the reason: 8 or 16 KB in place of 4 KB made no clear difference **(v6.0)**. The cause was not looked for further. Several WebSockets on one connection also share the speed of one TCP connection, where three connections get three shares.

## Limits

- All WebSockets of a connection go to one host and port. Their paths can differ, their host names cannot.
- `net_http`, `net_http2` and `net_grpc` open connections of their own and cannot share this one.
- The connection is not reopened by itself, and no pings are sent on an idle connection. To find out whether the server is still there, call `ws_ping()` on one of the WebSockets and go on calling `ws_recv()`, which takes in the answer; `ws_pong_count()` counts the answers.
- No compression (`permessage-deflate`), as in `net_ws`.
- The board is the client. Its own server (`net_http_server`) speaks HTTP/1.1 only.

## C: your own channels in one WebSocket

If you write the server too and it has no HTTP/2, one ordinary WebSocket can carry several channels: begin each binary message with a byte that names the channel, and hand it on by that byte at the other end.

```c
/* Call it from the one task that uses this ws_t. */
static bool channel_send(ws_t *ws, uint8_t channel, const void *data, size_t len)
{
    return ws_send_begin(ws, WS_BINARY, 1 + len) &&
           ws_send_part(ws, &channel, 1) && ws_send_part(ws, data, len);
}
```

This takes no more memory than one WebSocket, but three things that HTTP/2 brings are then up to you:

- **Large messages block the rest,** because a message cannot be interrupted by another one. Cut them into pieces of 1 to 4 KB, each with the channel byte, and add a flag for the last piece.
- **A slow reader blocks the rest,** because there is one queue for all. Either every channel is always read quickly, or the receiver tells the sender how much it may send on each channel.
- **Opening, closing and errors of a channel** need messages of their own.

Only one task may use a `ws_t`, for sending and receiving together. So let one task receive with a short timeout and send what other tasks put into a queue.

## Where to look in the code

| | |
|---|---|
| `components/net_ws_h2/` | the connection, the streams and the receiving task |
| `components/net_ws/include/net_ws.h`, `ws_attach()` | puts WebSocket framing on any transport; both the board's server and this component use it |
| `app_tests/integration/main/test_net_ws_h2_live.c` | tests, among them one slow reader, short messages next to long ones, a lost connection, and servers without support |
| `app_tests/integration/main/test_stress_live.c` | 3 HTTPS and 3 WSS connections at once, and the same with the WebSockets on one connection |
| `tools/h2_server.py`, `tools/ws_session.py` | the test server |
