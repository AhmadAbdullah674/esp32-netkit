# 04_wifi

Joins a Wi-Fi network (WPA2 or WPA3, 2.4 GHz) and stays joined, using the `net_wifi` and `net_provision` components.

The network name and password are entered once on the serial console and stored on the board (`/data/kv/wifi.ssid`, `/data/kv/wifi.pass`). They are not in the source or the binary, and every app on the board can use them afterwards.

## Run

Type the credentials yourself:
```bash
./run.sh 04_wifi          # the monitor asks for the Wi-Fi name and password
```

Or send them from a file (`wifi-cred.txt` in the repo root, git-ignored):
```
WIFI SSID: my network
WIFI password: my password
```
```bash
./run.sh 04_wifi wifi-set
```

To change them later, press Enter in the monitor during the first 3 seconds after reset, or run `wifi-set` again.

## Expected output

```
Press Enter within 3 s for setup (Wi-Fi and other settings)...
before Wi-Fi:
[diag] heap free=267392 min=262424 largest_block=131072 (bytes)
connected in 3600 ms
WIFI CONNECTED to "my network" (WPA2): ip 192.168.x.x, gateway 192.168.x.x, channel 8, signal -34 dBm
  MAC address in use: 02:11:22:33:44:55 (mode: private)
after Wi-Fi connect:
[diag] heap free=218344 min=215584 largest_block=110592 (bytes)
```

Wi-Fi costs about 49 KB of heap once connected.

## MAC address

By default the board does not show its factory address to the network. `net_wifi_set_mac_mode()` chooses:

| Mode | Address used |
|---|---|
| `"private"` (default) | random, made once and kept, so the router sees one stable device |
| `"random"` | new at every start; the router hands out a new IP each time |
| `"factory"` | the address burned into the chip (shown by esptool when flashing) |
| `"aa:bb:cc:dd:ee:ff"` | exactly this address |

If your router only admits listed devices, add the address printed in the status line, or use `"factory"`.

## Things to try

- Switch the access point off and on: the board reconnects by itself, waiting 1, 2, 4 ... up to 30 s between attempts.
- Enter a wrong password: the status line says `wrong password`.

## Slow connect after a quick reset

Resetting the board while it is connected can make the next connect take about 10 s instead of 3 to 4 s. The access point still holds the old session and refuses the new one for a moment (log line `Association refused temporarily`). It needs no fix.
