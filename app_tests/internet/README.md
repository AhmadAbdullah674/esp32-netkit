# Internet tests

Tests in which the board talks to public web sites. One command:

```
./run.sh internet
```

It flashes this project, stores `root_ca.pem` of this folder on the board (as `certs/root_ca.pem`, through the setup prompt) and waits for the result. The board needs Wi-Fi credentials (`./run.sh 04_wifi wifi-set`) and a network with internet access.

## What is tested

The board fetches `https://google.com/` and `https://www.google.com/` and prints each reply's status line and headers as the server sent them, then the sizes. The same from a computer:

```
curl -s -o /dev/null -D - -w "headers: %{size_header} bytes\nbody:    %{size_download} bytes\n" https://google.com
```

Beyond the integration tests this needs a name looked up in the public DNS, the clock set from the internet, a certificate chain from a public authority, and the reply of a server that is not ours.

## The root certificate

The board accepts a site only if its certificate leads back to a root certificate stored on the board. `root_ca.pem` here holds the root behind `google.com` and `www.google.com` (GTS Root R1, valid until 2036). A root certificate is public: it is the same file every browser ships. Nothing here is secret.

The file was made on a computer with

```
python tools/site_root.py google.com --out app_tests/internet/root_ca.pem
```

which connects to the site, lets the computer check the certificate as a browser would, and writes the root at the end of the checked chain, taken from the computer's own list of trusted roots. Run it again if the test starts to fail with `unknown certificate issuer` (the site has moved to another root), or with other host names to test other sites.

The test replaces the root certificate that was on the board. `./run.sh integration` puts the kit's test root back by itself; by hand: `./run.sh <app> put-file certs/root_ca.pem certs/root_ca.pem`.
