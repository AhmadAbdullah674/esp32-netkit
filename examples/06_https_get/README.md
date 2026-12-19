# 06_https_get

The board fetches pages from a web server on your computer, over plain HTTP and over HTTPS, using the `net_http` component. Every 10 seconds it gets a small page each way, then downloads 100 KB twice on one HTTPS connection, and prints the status, the size and the time of each.

Needs Wi-Fi credentials on the board (see `04_wifi`). The board and the computer must be on the same network, and that network must reach the internet: the board asks a time server for the date, which HTTPS needs to check a certificate.

## Run

```bash
./run.sh 06_https_get flash
./run.sh 06_https_get certs          # makes the test certificates in certs/ (only the first time)
./run.sh 06_https_get set-host       # stores this computer's address on the board (setting test.host)
./run.sh 06_https_get put-file certs/root_ca.pem certs/root_ca.pem    # the root certificate the board is to trust
./run.sh 06_https_get test-server    # terminal 1: HTTP on port 7781, HTTPS on 7782; leave it running
./run.sh 06_https_get monitor        # terminal 2: the board's output
```

`set-host` and `put-file` talk to the board over the serial port, so the monitor must be closed while they run (Ctrl+]). The first time, macOS may ask whether Python may accept incoming connections: allow it.

`put-file` shows the board taking the file:

```
setup> put certs/root_ca.pem 700 d6a5cd83
data> 
data> 
...
saved certs/root_ca.pem (700 bytes)
```

## Expected output

```
Press Enter within 3 s for setup (Wi-Fi and other settings)...
Wi-Fi connected. Clock: 2026-12-18 08:38:47 UTC
GET http://<computer-ip>:7781/hello: status 200, 27 bytes in 244 ms: "hello from the test server"
GET https://<computer-ip>:7782/hello: status 200, 27 bytes in 2153 ms: "hello from the test server"
connected to https://<computer-ip>:7782 in 2100 ms
  /big?size=100000: status 200, 100000 bytes in 362 ms
  /big?size=100000: status 200, 100000 bytes in 398 ms
[diag] heap free=208936 min=176744 largest_block=110592 (bytes)
[diag]   main             core=0   prio=1  stack_free=4644
...
GET http://<computer-ip>:7781/hello: status 200, 27 bytes in 36 ms: "hello from the test server"
```

The monitor also shows ESP-IDF's own log lines (`I (...) wifi: ...`), left out here. The `[diag]` lines list free memory and each task's free stack; `...` stands for the other tasks.

An HTTPS request on a new connection takes about 2 seconds: almost all of it is the TLS handshake, which this chip computes in software. The 100 KB downloads show what follows once a connection is open: the second one needs no handshake, because `http_client_request()` uses the connection again.

## What HTTPS needs

- **The root certificate** that signed the server's certificate, on the board as `certs/root_ca.pem`. Here that is the test root from `certs/`; for a server on the internet it is the root of that server's certificate chain.
- **The right time.** A certificate is valid between two dates. `net_time_sync()` gets the time from the internet after Wi-Fi connects.

There is no switch to skip a check. When one fails, the call fails and `net_last_error()` says why. With a root on the board that did not sign the server's certificate, the board printed:

```
GET https://<computer-ip>:7782/hello failed: unknown certificate issuer
connecting to https://<computer-ip>:7782 failed: unknown certificate issuer
```

A status such as 404 is not a failure: the call succeeds and `resp.status` holds the number.

## Two ways to ask

- `http_get()` and `http_post()`: one call. The whole body lands in your buffer; a body larger than the buffer is a failure.
- `http_client_open()`, `http_client_request()`, `http_client_read()`: the body arrives in pieces, so it may be of any size, and the connection stays open for the next request. On HTTPS this saves a handshake per request.

## Things to try

- Stop the test server: the requests fail with `connection refused`, and work again when it is back.
- Ask for other pages of the test server (the list is at the top of `tools/test_server.py`): `/status?code=404`, `/chunked`, `/slow`.
- Send something: `http_post(url, "text/plain", "hi", 2, body, sizeof(body), &resp)` to `/echo` returns the same bytes.
- Talk to a server on the internet: `python tools/site_root.py HOST --out root.pem` (after `. ./env.sh`) finds its root certificate, `./run.sh 06_https_get put-file root.pem certs/root_ca.pem` puts it on the board. Then change the addresses in `app_main()`.
