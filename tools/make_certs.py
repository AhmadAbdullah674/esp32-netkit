#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0
"""Make the test certificates for TLS: one root certificate that both sides
use, and the certificates signed by it.

Usage: make_certs.py [--dir certs] [--host ADDRESS] [--if-needed] [--force] [--quiet]

Files, in certs/ at the top of the repo (git-ignored; never commit keys):

  root_ca.pem / root_ca.key     the root. The board trusts root_ca.pem when
                                it is the client; programs on this computer
                                trust it when the board is the server.
  board.pem / board.key         the board's certificate when it is the
                                server. Names: esp32.test, 127.0.0.1.
  server.pem / server.key       this computer's test server. Names:
                                localhost, 127.0.0.1 and --host (this
                                computer's network address).
  wrong_host.pem / .key         signed by the root, but for another host
  expired.pem / .key            signed by the root, but expired last year
  other_ca.pem / .key           a second root that nobody trusts
  wrong_issuer.pem / .key       for this computer, but signed by other_ca

The root and the board's certificate are made once and kept (the test
firmware has them built in). The others are cheap and made again on every
run, because this computer's address can change; with --if-needed they are
kept when they still fit (for servers started one by one, by hand).

These are test certificates: the keys lie unprotected on disk.
"""
import argparse
import datetime
import ipaddress
import os
import sys

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_DIR = os.path.join(ROOT, 'certs')
BOARD_NAME = 'esp32.test'       # the name clients check when the board is the server
DAY = datetime.timedelta(days=1)


def _name(common_name):
    return x509.Name([x509.NameAttribute(NameOID.ORGANIZATION_NAME, 'esp32-netkit test'),
                      x509.NameAttribute(NameOID.COMMON_NAME, common_name)])


def _write(directory, stem, cert, key):
    with open(os.path.join(directory, stem + '.pem'), 'wb') as f:
        f.write(cert.public_bytes(serialization.Encoding.PEM))
    key_path = os.path.join(directory, stem + '.key')
    with open(os.open(key_path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600), 'wb') as f:
        f.write(key.private_bytes(serialization.Encoding.PEM,
                                  serialization.PrivateFormat.TraditionalOpenSSL,
                                  serialization.NoEncryption()))


def _load(directory, stem):
    with open(os.path.join(directory, stem + '.pem'), 'rb') as f:
        cert = x509.load_pem_x509_certificate(f.read())
    with open(os.path.join(directory, stem + '.key'), 'rb') as f:
        key = serialization.load_pem_private_key(f.read(), None)
    return cert, key


def make_root(common_name, days=3650):
    """A self-signed root certificate (ECDSA P-256: small and quick on the board)."""
    key = ec.generate_private_key(ec.SECP256R1())
    now = datetime.datetime.now(datetime.timezone.utc)
    cert = (x509.CertificateBuilder()
            .subject_name(_name(common_name)).issuer_name(_name(common_name))
            .public_key(key.public_key()).serial_number(x509.random_serial_number())
            .not_valid_before(now - DAY).not_valid_after(now + days * DAY)
            .add_extension(x509.BasicConstraints(ca=True, path_length=0), critical=True)
            .add_extension(x509.KeyUsage(digital_signature=True, key_cert_sign=True, crl_sign=True,
                                         content_commitment=False, key_encipherment=False,
                                         data_encipherment=False, key_agreement=False,
                                         encipher_only=False, decipher_only=False), critical=True)
            .add_extension(x509.SubjectKeyIdentifier.from_public_key(key.public_key()), critical=False)
            .sign(key, hashes.SHA256()))
    return cert, key


def make_leaf(issuer, names, first_day=-1, last_day=825):
    """A server certificate for the given names (host names and addresses),
    signed by issuer = (cert, key). Days are counted from today."""
    ca_cert, ca_key = issuer
    key = ec.generate_private_key(ec.SECP256R1())
    now = datetime.datetime.now(datetime.timezone.utc)
    alt = []
    for n in names:
        try:
            alt.append(x509.IPAddress(ipaddress.ip_address(n)))
        except ValueError:
            alt.append(x509.DNSName(n))
    cert = (x509.CertificateBuilder()
            .subject_name(_name(names[0])).issuer_name(ca_cert.subject)
            .public_key(key.public_key()).serial_number(x509.random_serial_number())
            .not_valid_before(now + first_day * DAY).not_valid_after(now + last_day * DAY)
            .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
            .add_extension(x509.SubjectAlternativeName(alt), critical=False)
            .add_extension(x509.KeyUsage(digital_signature=True, key_cert_sign=False, crl_sign=False,
                                         content_commitment=False, key_encipherment=False,
                                         data_encipherment=False, key_agreement=False,
                                         encipher_only=False, decipher_only=False), critical=True)
            .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]), critical=False)
            .add_extension(x509.AuthorityKeyIdentifier.from_issuer_public_key(ca_key.public_key()),
                           critical=False)
            .sign(ca_key, hashes.SHA256()))
    return cert, key


def _usable(directory, stem, days_needed=30):
    try:
        cert, _ = _load(directory, stem)
    except (OSError, ValueError):
        return False
    return cert.not_valid_after_utc > datetime.datetime.now(datetime.timezone.utc) + days_needed * DAY


def _server_fits(directory, root, host):
    """True if the test servers' certificates are there, signed by this root,
    and the good one names this host."""
    try:
        for stem in ('server', 'wrong_host', 'expired', 'wrong_issuer', 'other_ca'):
            _load(directory, stem)
        cert, _ = _load(directory, 'server')
        cert.verify_directly_issued_by(root[0])
        names = cert.extensions.get_extension_for_class(x509.SubjectAlternativeName).value
    except Exception:       # missing, unreadable, or signed by an earlier root
        return False
    return _usable(directory, 'server') and host in [str(name.value) for name in names]


def ensure(directory=DEFAULT_DIR, host=None, force=False, say=print, if_needed=False):
    """Create what is missing; with host, also (re)make the certificates of
    this computer's test servers (with if_needed: only if they do not fit
    this host any more). Returns the directory."""
    os.makedirs(directory, exist_ok=True)

    if force or not _usable(directory, 'root_ca'):
        _write(directory, 'root_ca', *make_root('esp32-netkit test root'))
        say(f'made {directory}/root_ca.pem (new root: the test firmware must be rebuilt)')
        force = True
    root = _load(directory, 'root_ca')

    if force or not _usable(directory, 'board'):
        _write(directory, 'board', *make_leaf(root, [BOARD_NAME, '127.0.0.1'], last_day=3650))
        say(f'made {directory}/board.pem')

    if host is not None and not (if_needed and not force and _server_fits(directory, root, host)):
        here = ['localhost', '127.0.0.1'] + ([host] if host not in ('localhost', '127.0.0.1') else [])
        other = make_root('untrusted test root')
        _write(directory, 'other_ca', *other)
        _write(directory, 'server', *make_leaf(root, here))
        _write(directory, 'wrong_host', *make_leaf(root, ['wrong-host.test', '192.0.2.1']))
        _write(directory, 'expired', *make_leaf(root, here, first_day=-730, last_day=-365))
        _write(directory, 'wrong_issuer', *make_leaf(other, here))
        say(f'made the test servers\' certificates in {directory}/ for {", ".join(here)}')
    return directory


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--dir', default=DEFAULT_DIR)
    ap.add_argument('--host', help="this computer's network address, for its test servers")
    ap.add_argument('--if-needed', action='store_true',
                    help='with --host: keep the test servers\' certificates if they are for this address')
    ap.add_argument('--force', action='store_true', help='make a new root as well')
    ap.add_argument('--quiet', action='store_true')
    args = ap.parse_args()
    ensure(args.dir, args.host, args.force, (lambda text: None) if args.quiet else print, args.if_needed)
    return 0


if __name__ == '__main__':
    sys.exit(main())
