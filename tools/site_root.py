#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""Find the root certificate(s) that a web site's certificate leads back to.

The board accepts a TLS server only if its certificate was issued, directly
or through a chain, by a root certificate stored on the board
(certs/root_ca.pem). This program finds that root for a public site:

    tools/site_root.py google.com
    tools/site_root.py google.com --out app_tests/internet/root_ca.pem
    ./run.sh <app> put-file app_tests/internet/root_ca.pem certs/root_ca.pem

It connects to the site from this computer, which checks the certificate
as a browser would, and takes the root at the end of the checked chain from
this computer's own list of trusted roots - not from what the site sent.

A site may have two certificates, one with an ECDSA key and one with an
RSA key, issued under different roots; which one a client gets depends on
what it offers. Both are asked for, and both roots are written.

Needs Python 3.10 or newer (the one ./run.sh uses will do).
"""
import argparse
import hashlib
import socket
import ssl
import sys

# One connection for each kind of key a server's certificate can have. TLS
# 1.2, as the board speaks, because there the cipher list decides the kind.
KINDS = (
    ('ECDSA', 'ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-ECDSA-AES256-GCM-SHA384:ECDHE-ECDSA-CHACHA20-POLY1305'),
    ('RSA', 'ECDHE-RSA-AES128-GCM-SHA256:ECDHE-RSA-AES256-GCM-SHA384:ECDHE-RSA-CHACHA20-POLY1305'),
)


def checked_chain(host, port, ciphers):
    """Connect, let this computer check the certificate, and return the
    chain it accepted: DER certificates, the site's first, the root last."""
    ctx = ssl.create_default_context()
    if ctx.cert_store_stats()['x509_ca'] == 0:
        try:
            import certifi          # this Python has no list of roots of its own
            ctx.load_verify_locations(certifi.where())
        except ImportError:
            pass
    ctx.maximum_version = ssl.TLSVersion.TLSv1_2
    ctx.set_ciphers(ciphers)
    with socket.create_connection((host, port), timeout=10) as raw:
        with ctx.wrap_socket(raw, server_hostname=host) as tls:
            if hasattr(tls, 'get_verified_chain'):              # Python 3.13 and newer
                return [bytes(der) for der in tls.get_verified_chain()]
            if hasattr(tls._sslobj, 'get_verified_chain'):      # Python 3.10 to 3.12
                import _ssl
                return [cert.public_bytes(_ssl.ENCODING_DER) for cert in tls._sslobj.get_verified_chain()]
    sys.exit('ERROR: this Python (%s) cannot tell which chain it checked. Use Python 3.10 or newer;\n'
             '       ./run.sh runs the right one.' % sys.version.split()[0])


def describe(der):
    """Name, expiry and fingerprint of a certificate, for people."""
    text = 'SHA-256 ' + hashlib.sha256(der).hexdigest().upper()
    try:
        from cryptography import x509
        cert = x509.load_der_x509_certificate(der)
        text = '%s, valid until %s, %s' % (cert.subject.rfc4514_string(),
                                           cert.not_valid_after_utc.strftime('%Y-%m-%d'), text)
    except ImportError:
        pass
    return text


def roots_of(host, port=443, log=print):
    """The roots this computer accepts for host: {DER: description}."""
    roots, problems = {}, []
    for kind, ciphers in KINDS:
        try:
            chain = checked_chain(host, port, ciphers)
        except ssl.SSLCertVerificationError as e:
            sys.exit('ERROR: this computer does not accept the certificate of %s: %s' % (host, e.verify_message))
        except (ssl.SSLError, OSError) as e:
            problems.append('%s: %s' % (kind, e))       # usually: the site has no certificate of this kind
            continue
        root = chain[-1]
        log('%s, %s certificate: %d certificates in the chain, root: %s'
            % (host, kind, len(chain), describe(root)))
        roots[root] = describe(root)
    if not roots:
        sys.exit('ERROR: could not connect to %s:%d:\n  %s' % (host, port, '\n  '.join(problems)))
    return roots


def main():
    parser = argparse.ArgumentParser(description='Find the root certificate(s) behind a web site\'s certificate.')
    parser.add_argument('host', nargs='+', help='host name, e.g. google.com (or host:port)')
    parser.add_argument('--out', metavar='FILE', help='write the PEM here instead of printing it')
    args = parser.parse_args()

    roots = {}
    log = print if args.out else (lambda *a: print(*a, file=sys.stderr))
    for item in args.host:
        host, _, port = item.partition(':')
        roots.update(roots_of(host, int(port) if port else 443, log))

    pem = ''.join('# %s\n%s' % (text, ssl.DER_cert_to_PEM_cert(der)) for der, text in roots.items())
    if args.out:
        with open(args.out, 'w', encoding='ascii') as f:
            f.write(pem)
        print('%d root certificate(s) written to %s (%d bytes)' % (len(roots), args.out, len(pem)))
    else:
        sys.stdout.write(pem)


if __name__ == '__main__':
    main()
