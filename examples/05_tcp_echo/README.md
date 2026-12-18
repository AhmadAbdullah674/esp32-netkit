# 05_tcp_echo

The board talks to an echo server on your computer over TCP and UDP, using the `net_socket` component. Every second it sends a numbered message each way, checks the reply and prints the round-trip time. If the server goes away it keeps trying to reconnect.

Needs Wi-Fi credentials on the board (see `04_wifi`). The board and the computer must be on the same network.

## Run

```bash
./run.sh 05_tcp_echo flash
./run.sh 05_tcp_echo set-host        # stores this computer's address on the board (setting echo.host)
./run.sh 05_tcp_echo echo-server     # terminal 1: the server, port 7777; leave it running
./run.sh 05_tcp_echo monitor         # terminal 2: the board's output
```

The first time, macOS may ask whether Python may accept incoming connections: allow it.

## Expected output

```
Wi-Fi connected. Echo server: 192.168.x.x port 7777
TCP connected
TCP #1: echo ok in 11 ms
UDP #1: echo ok in 12 ms
TCP #2: echo ok in 14 ms
UDP #2: echo ok in 7 ms
```

Stop the server with Ctrl+C and the board reports it, then retries every 3 s:

```
TCP: connection closed by the other side
TCP connection lost, reconnecting
TCP connect to 192.168.x.x:7777 failed: connection refused. Is the echo server running? Retrying in 3 s
```

## TCP or UDP?

- **TCP** is a connection: bytes arrive complete and in order, or the call fails. Use it unless there is a reason not to.
- **UDP** sends single datagrams with no connection and no delivery guarantee. A lost datagram is simply gone, which is why the example only reports a missing echo and carries on.

## Things to try

- Point the board at another machine: `./run.sh 05_tcp_echo set echo.host 192.168.1.50`.
- Use a name instead of an address; `net_tcp_connect` resolves it through DNS.
- Make the board the server: see `net_tcp_listen` and `net_tcp_accept` in `net_socket.h`, and the echo server in `app_tests/main/test_net_socket.c`.
