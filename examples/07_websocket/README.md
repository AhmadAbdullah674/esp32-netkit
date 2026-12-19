# 07_websocket

The board keeps a WebSocket open to a server on your computer, using the `net_ws` component. A WebSocket is one connection that stays open, on which either side may send a message at any time: text or binary. Every 2 seconds the board sends one of each and the server sends them back. If the connection ends, the board connects again.

The connection is encrypted (`wss://`). Needs Wi-Fi credentials on the board (see `04_wifi`). The board and the computer must be on the same network, and that network must reach the internet: the board asks a time server for the date, which TLS needs to check a certificate.

## Run

```bash
./run.sh 07_websocket flash
./run.sh 07_websocket certs          # makes the test certificates in certs/ (only the first time)
./run.sh 07_websocket set-host       # stores this computer's address on the board (setting test.host)
./run.sh 07_websocket put-file certs/root_ca.pem certs/root_ca.pem    # the root certificate the board is to trust
./run.sh 07_websocket test-server    # terminal 1: ws:// on port 7781, wss:// on 7782; leave it running
./run.sh 07_websocket monitor        # terminal 2: the board's output
```

`set-host` and `put-file` talk to the board over the serial port, so the monitor must be closed while they run (Ctrl+]). If you ran `06_https_get` before, the address and the certificate are already on the board. The first time, macOS may ask whether Python may accept incoming connections: allow it.

## Expected output

```
Press Enter within 3 s for setup (Wi-Fi and other settings)...
Wi-Fi connected.
WebSocket open to wss://<computer-ip>:7782/ws in 2100 ms
text: "hello 1 from the board"
binary: 200 bytes, the same as sent
text: "hello 2 from the board"
binary: 200 bytes, the same as sent
text: "hello 3 from the board"
binary: 200 bytes, the same as sent
text: "hello 4 from the board"
binary: 200 bytes, the same as sent
binary: 200 bytes, the same as sent
text: "pong-ok"
text: "hello 6 from the board"
binary: 200 bytes, the same as sent
```

Opening takes about 2 seconds, nearly all of it the TLS handshake. After that a message and its echo take a few milliseconds.

Every fifth round the board sends the text `ping-me` in place of its hello. The test server answers that with a *ping*, a control message that asks "are you there?". `ws_recv()` answers pings by itself and does not hand them to the program; the server then sends the text `pong-ok`. That is why round 5 shows the binary echo and `pong-ok` and no hello.

Stop the server with Ctrl+C and the board reports it, then retries every 3 seconds until the server is back:

```
the server closed the connection (code 1006)
connecting to wss://<computer-ip>:7782/ws failed: connection refused. Is the test server running? Retrying in 3 s
connecting to wss://<computer-ip>:7782/ws failed: connection refused. Is the test server running? Retrying in 3 s
connecting to wss://<computer-ip>:7782/ws failed: connection refused. Is the test server running? Retrying in 3 s
WebSocket open to wss://<computer-ip>:7782/ws in 2058 ms
text: "hello 1 from the board"
binary: 200 bytes, the same as sent
```

Code 1006 means the connection ended without a goodbye. A server that closes properly gives its own code, which `ws_close_code()` returns.

## Things to try

- Without encryption: use `"ws://%s:7781/ws"` in `app_main()`. Opening then takes a few hundred milliseconds, and no certificate or clock is needed.
- Other commands of the test server (the list is at the top of `tools/ws_session.py`): send the text `close-me` and the server closes with code 4001; `big:5000` makes it send 5000 bytes as one binary message, which arrives in pieces because the buffer here holds 255 bytes (`msg.final` marks the last piece).
- Send a message that is not in one buffer: `ws_send_begin()` with the total length, then `ws_send_part()` as often as needed.
- A WebSocket server on the board itself: see `08_http_server`.
- Several WebSockets to one server: each `ws_connect()` opens a connection of its own. `13_ws_h2` puts them on one connection, if the server supports that.
