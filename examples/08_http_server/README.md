# 08_http_server

The board is a web server, using the `net_http_server` component. It serves a page for a browser, a status line, a note that can be stored and read back, and a WebSocket that sends the status every second. With a certificate on the board it serves the same over HTTPS.

Needs Wi-Fi credentials on the board (see `04_wifi`). The computer or phone you use must be on the same network.

## Run

```bash
./run.sh 08_http_server flash
./run.sh 08_http_server monitor      # the board prints its address
```

## Expected output

```
Press Enter within 3 s for setup (Wi-Fi and other settings)...
Serving on http://<board-ip>/
Serving on https://<board-ip>/ as well
```

The `https` line appears only when the board has a certificate and its key (see HTTPS below).

From the computer:

```
$ curl http://<board-ip>/status
up 9 s, Wi-Fi signal -32 dBm, connections open: 1
$ curl -d "remember the milk" http://<board-ip>/note
saved
$ curl http://<board-ip>/note
remember the milk
$ curl -i http://<board-ip>/nothing-here
HTTP/1.1 404 Not Found
Content-Type: text/plain
Content-Length: 24

nothing at this address
```

The note is stored in the board's flash, so it is still there after a reset.

Open `http://<board-ip>/` in a browser. The page opens a WebSocket to the board and shows the status line, which changes every second. Type in the box and press Enter: the text goes to the board and comes back as `the board received: ...`.

Meanwhile the board prints what it was sent, and every 30 seconds its memory and tasks:

```
note stored: "remember the milk"
WebSocket message: "typed in the page"
[diag] heap free=206264 min=167584 largest_block=110592 (bytes)
[diag]   main             core=0   prio=1  stack_free=5924
[diag]   http_server      core=any prio=5  stack_free=1852
...
least stack a connection had left: 1644 bytes
```

## HTTPS

The board needs a certificate and the key that belongs to it, as `certs/server.pem` and `certs/server.key` in its storage. The test certificates in `certs/` include a pair for the board:

```bash
./run.sh 08_http_server certs        # makes the test certificates in certs/ (only the first time)
./run.sh 08_http_server put-file certs/board.pem certs/server.pem
./run.sh 08_http_server put-file certs/board.key certs/server.key
```

`put-file` talks to the board over the serial port, so the monitor must be closed while it runs (Ctrl+]). The key is not shown on the console while it is sent. After the next start the board serves both:

```
$ curl --cacert certs/root_ca.pem --resolve esp32.test:443:<board-ip> https://esp32.test/status
up 10 s, Wi-Fi signal -32 dBm, connections open: 1
```

The test certificate is made out to the name `esp32.test`. `--resolve` tells `curl` that this name is the board, and `--cacert` gives it the root that signed the certificate. A browser shows a warning for `https://<board-ip>/`, because it does not know the test root.

## How it works

- `ROUTES` lists what the server answers: a method, a path and the function to call. Anything else gets 404, or 405 when the path exists for another method.
- Each connection is served by a task of its own, up to 4 at a time (`max_connections`). A handler may therefore run for as long as its connection lives, as the WebSocket handler does, without holding up the other clients.
- A plain connection costs a 4 KB stack and about 1.4 KB of memory while it is open; an HTTPS connection a 6 KB stack and about 28 KB more. The handshake of an HTTPS connection takes the board about a second.
- `least stack a connection had left` is the smallest amount of stack any connection task had free so far; it is 0 as long as there has been no connection. If a handler of yours brings it near zero, raise `stack_bytes` in the configuration.

## Things to try

- Add a route: a line in `ROUTES` and a function. `http_req_param(req, "name", value, sizeof(value))` reads `?name=...` from the address.
- `curl -I http://<board-ip>/` asks for the headers only (HEAD); the server answers it from the GET route.
- Send a reply whose length is not known in advance: `http_reply_begin(req, 200, "text/plain", NULL, -1)`, then `http_reply_write()` as often as needed.
- Open the page on several devices at once. Each open page holds one of the 4 connections; a fifth client waits until one closes. Raise `max_connections` in the configuration if you need more.
