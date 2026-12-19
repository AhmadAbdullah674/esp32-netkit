/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * net_tls - encrypted connections (TLS) on mbedTLS.
 *
 * A TLS connection is a TCP connection where the server first proves who
 * it is with a certificate, and everything after that is encrypted.
 *
 * The server's certificate is accepted only if all of these hold:
 *   - it was issued (directly or through a chain) by a root certificate
 *     the board trusts,
 *   - it is for the host name or address being connected to,
 *   - today's date is inside its validity period.
 * There is no switch to skip these checks.
 *
 * Trusted root certificate: the PEM file STORAGE_PATH_ROOT_CA
 * ("certs/root_ca.pem" in storage), read at the first connection, or the
 * one given to net_tls_set_ca_pem(). The file may hold several certificates.
 *
 * Before connecting: storage_mount(), Wi-Fi up, and the clock set
 * (net_time_sync), because the date check needs it.
 *
 * All connections share one configuration and one copy of the root
 * certificate. Handshakes take turns, one outgoing and one incoming at a
 * time: a handshake is the moment of highest memory use.
 *
 * Failure reasons are read with net_last_error() (net_socket.h), e.g.
 * "certificate expired", "certificate is for a different host",
 * "unknown certificate issuer".
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net_socket.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct net_tls net_tls_t;

/* Trust the root certificate(s) in this PEM text, replacing the current
 * ones. Fails while any TLS connection is open, or if the text is not a
 * certificate. */
bool net_tls_set_ca_pem(const char *pem);

/* Forget the loaded root certificate, so the next connection reads the
 * file in storage again. Fails while any TLS connection is open. */
bool net_tls_reload_ca(void);

/* ---- Client side ------------------------------------------------------ */

/* Connect to host:port and complete the TLS handshake. host is also the
 * name the certificate must be for. Returns NULL on failure. */
net_tls_t *net_tls_open(const char *host, uint16_t port, uint32_t timeout_ms);

/* The same, and also agree with the server on the protocol spoken inside
 * the connection (ALPN), for example "h2" for HTTP/2. Fails if the server
 * does not choose this protocol. protocol must stay valid while the
 * connection is open: pass a string constant. */
net_tls_t *net_tls_open_alpn(const char *host, uint16_t port, const char *protocol, uint32_t timeout_ms);

/* ---- Server side: this device proves who it is ----------------------- */

/*
 * A TLS server needs its own certificate and the private key belonging to
 * it: the PEM files STORAGE_PATH_SERVER_CERT ("certs/server.pem") and
 * STORAGE_PATH_SERVER_KEY ("certs/server.key") in storage, read at the
 * first accepted connection, or the ones given here. The certificate file
 * may continue with the intermediate certificates of its chain.
 * Clients are not asked for a certificate.
 * Fails while any TLS connection is open, or if the texts are not valid.
 */
bool net_tls_set_server_cert_pem(const char *cert_pem, const char *key_pem);

/* Do the server's side of the handshake on a connection from
 * net_tcp_accept(). The socket then belongs to the result; on failure it
 * is closed and NULL is returned. */
net_tls_t *net_tls_accept(net_sock_t sock, uint32_t timeout_ms);

/* ---- Both sides -------------------------------------------------------- */

/* Send all len bytes, or fail. */
bool net_tls_send(net_tls_t *tls, const void *data, size_t len, uint32_t timeout_ms);

/* Send as much as the network takes now, without waiting. See
 * net_conn_send_some(). */
int net_tls_send_some(net_tls_t *tls, const void *data, size_t len);

/* Receive up to cap bytes.
 * Returns the byte count, NET_CLOSED, NET_TIMEOUT or NET_ERROR. */
int net_tls_recv(net_tls_t *tls, void *buf, size_t cap, uint32_t timeout_ms);

/* Wait until the network has brought something or takes something. May run
 * while another task uses the connection. See net_conn_wait(). */
int net_tls_wait(net_tls_t *tls, int what, uint32_t timeout_ms);

/* Say goodbye to the server and free everything. NULL is ignored. */
void net_tls_close(net_tls_t *tls);

/* Number of TLS connections open right now. */
int net_tls_open_count(void);

#ifdef __cplusplus
}
#endif
