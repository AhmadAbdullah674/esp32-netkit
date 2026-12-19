# 13_ws_h2

Three WebSockets on one TCP connection. The board opens one encrypted HTTP/2 connection to a server on your computer and carries three WebSockets on it, with the `net_ws_h2` component. One task serves all three: every 2 seconds it sends a message on each and prints what comes back.

The server must support WebSockets over HTTP/2 (RFC 8441), and many do not. The example handles both cases: if the server does not offer it, the board opens a connection for each WebSocket with `ws_connect()`. Sending, receiving and closing are the same either way. [docs/websocket-sharing.md](../../docs/websocket-sharing.md) explains when sharing is worth it.

Needs Wi-Fi credentials on the board (see `04_wifi`). The board and the computer must be on the same network, and the board needs the internet once at start, for the time: TLS checks the dates of certificates.

## Run

```bash
./run.sh 13_ws_h2 flash
./run.sh 13_ws_h2 set-host      # stores this computer's address on the board (setting echo.host)
./run.sh 13_ws_h2 h2-server     # terminal 1: the test server, port 7786; leave it running
./run.sh 13_ws_h2 monitor       # terminal 2: the board's output
```

The first time, macOS may ask whether Python may accept incoming connections: allow it.

## Expected output

Copied from the board (the list of tasks is shortened; the times vary):

```
3 WebSockets on 1 connection(s), open after 2064 ms
[diag] heap free=142544 min=140920 largest_block=110592 (bytes)
[diag]   main             core=0   prio=1  stack_free=5020
[diag]   ws_h2            core=any prio=6  stack_free=2096
...
  0: "message 1 on WebSocket 0"
  1: "message 1 on WebSocket 1"
  2: "message 1 on WebSocket 2"
  0: "message 2 on WebSocket 0"
...
```

Almost all of the 2 seconds is the one TLS handshake. Stop the server while the example runs, and start it again a few seconds later:

```
Connection lost: the server closed the connection
No shared connection: connection refused. Trying one for each
WebSocket 0: connection refused. Is the server running?
3 WebSockets on 1 connection(s), open after 1793 ms
```

## A server without HTTP/2

`tools/test_server.py` speaks HTTP/1.1 only, as many WebSocket servers do. Store its port on the board and start it in place of the other server. `set` uses the serial line, so close the monitor first (Ctrl+]):

```bash
./run.sh 13_ws_h2 set ws.port 7782
./run.sh 13_ws_h2 test-server   # terminal 1, in place of h2-server
./run.sh 13_ws_h2 monitor       # terminal 2
```

```
No shared connection: the server does not speak HTTP/2 on this port. Trying one for each
3 WebSockets on 3 connection(s), open after 7122 ms
[diag] heap free=138036 min=130632 largest_block=110592 (bytes)
...
  0: "message 1 on WebSocket 0"
  1: "message 1 on WebSocket 1"
  2: "message 1 on WebSocket 2"
```

It takes longer because it is four TLS handshakes: one to ask for HTTP/2, and one for each WebSocket.

`./run.sh 13_ws_h2 set ws.port 7786` goes back to the first server.

## What to look at in `main/main.c`

- **`open_all()`**: `ws_h2_open()` and `ws_h2_connect()`, or `ws_connect()` for each.
- **`talk()`** uses `ws_h2_wait()` to wait for all three at once, and then `ws_recv()` with a timeout of 0. Without a shared connection it asks each one in turn.
- **`close_all()`**: the WebSockets first, then the connection they are on. `ws_h2_close()` refuses the other order.
- When the server goes away, all three WebSockets report it, and the example starts again from `open_all()`.

## Things to try

- A task for each WebSocket instead of one for all: each may call `ws_send_text()` and `ws_recv()` on its own `ws_t` at any time.
- Other addresses and messages of the test server: `tools/h2_server.py` and `tools/ws_session.py` list them. `big:20000` as a message makes the server send 20,000 bytes on that WebSocket.
- Other subprotocols or a login: the last argument of `ws_h2_connect()` takes extra header lines, for example `"Authorization: Bearer ...\r\n"`.
