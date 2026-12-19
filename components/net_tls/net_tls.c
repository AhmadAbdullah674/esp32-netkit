/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* net_tls implementation: mbedTLS 4 (PSA crypto) over a non-blocking socket. */

#include "net_tls.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "lwip/sockets.h"
#include "mbedtls/pk.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "net_tls_dynamic.h"
#include "osal.h"
#include "psa/crypto.h"
#include "sdkconfig.h"
#include "storage.h"

#define EARLIEST_VALID_TIME  1704067200     /* 2024-01-01: an unset clock is far below this */
#define BIO_FAILED           (-0x004E)      /* any negative value other than WANT_READ/WRITE */
#define RECORD_HEAD          5              /* bytes in front of each TLS record */

struct net_tls {
    mbedtls_ssl_context ssl;
    net_sock_t sock;
    bool counted;           /* included in s_open_count */
    uint8_t head[RECORD_HEAD];  /* the first bytes of a record header that has not arrived whole */
    uint8_t head_len;
    /* Only for net_tls_open_alpn(): a configuration of its own, because
     * the protocol name is part of the configuration, and the list mbedTLS
     * keeps a pointer to. */
    mbedtls_ssl_config *alpn_conf;
    const char *alpn_list[2];
};

/* Shared by every connection, guarded by s_lock (held only briefly). */
static osal_mutex_t s_lock;
static int s_open_count;    /* sessions that use the shared configuration, from set-up to close */

/* A handshake is the moment of highest memory use, so handshakes take
 * turns: one outgoing and one incoming at a time. They are two turns, not
 * one, so that the board can connect to a server on itself (127.0.0.1),
 * where both ends of one handshake run at the same moment. */
static osal_mutex_t s_client_turn;
static osal_mutex_t s_server_turn;

static mbedtls_ssl_config s_conf;           /* client side */
static mbedtls_x509_crt s_ca;
static bool s_conf_ready;
static bool s_ca_loaded;

static mbedtls_ssl_config s_srv_conf;       /* server side */
static mbedtls_x509_crt s_srv_cert;
static mbedtls_pk_context s_srv_key;
static bool s_srv_conf_ready;
static bool s_srv_cert_loaded;

__attribute__((constructor)) static void net_tls_create_locks(void)
{
    s_lock = osal_mutex_create();
    s_client_turn = osal_mutex_create();
    s_server_turn = osal_mutex_create();
}

static int64_t now_ms(void)
{
    return (int64_t)osal_time_ms();
}

static uint32_t ms_left(int64_t deadline)
{
    int64_t left = deadline - now_ms();
    return left > 0 ? (uint32_t)left : 0;
}

/* ---- Memory ------------------------------------------------------------ */

/* mbedTLS often turns "no memory" into another reason on the way up, even
 * into "unknown certificate issuer". So the allocations that fail are
 * counted: the linker sends them through here (--wrap in CMakeLists.txt). */
static atomic_uint s_failed_allocs;

void *__real_esp_mbedtls_mem_calloc(size_t n, size_t size);

void *__wrap_esp_mbedtls_mem_calloc(size_t n, size_t size)
{
    void *p = __real_esp_mbedtls_mem_calloc(n, size);
    if (p == NULL) {
        atomic_fetch_add(&s_failed_allocs, 1);
    }
    return p;
}

/* ---- mbedTLS reads and writes the socket through these ----------------- */

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    int n = send(((net_tls_t *)ctx)->sock, buf, len, 0);
    if (n >= 0) {
        return n;
    }
    return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_WRITE : BIO_FAILED;
}

/* mbedTLS asks for the header of a record first. It gets a header whole or
 * not at all: with CONFIG_MBEDTLS_DYNAMIC_BUFFER, ESP-IDF's code reads it
 * into a local array, and what had arrived would be lost when the function
 * returns to wait for the rest. Other requests that are as short as a header
 * are treated the same way. That does no harm, because mbedTLS repeats a
 * request with the same length until it is met. */
static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    net_tls_t *tls = ctx;
#if CONFIG_MBEDTLS_DYNAMIC_BUFFER
    if (!net_tls_dynamic_fits(&tls->ssl, buf, len)) {
        return MBEDTLS_ERR_SSL_BUFFER_TOO_SMALL;
    }
#endif
    if (tls->head_len >= len) {
        return BIO_FAILED;      /* not the same request again: does not happen */
    }
    bool is_head = len <= sizeof(tls->head);
    int n = is_head ? recv(tls->sock, tls->head + tls->head_len, len - tls->head_len, 0)
                    : recv(tls->sock, buf, len, 0);
    if (n < 0) {
        return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_READ : BIO_FAILED;
    }
    if (n == 0 || !is_head) {
        return n;       /* 0: the other side closed the connection */
    }
    tls->head_len += (uint8_t)n;
    if (tls->head_len < len) {
        return MBEDTLS_ERR_SSL_WANT_READ;
    }
    memcpy(buf, tls->head, len);
    tls->head_len = 0;
    return (int)len;
}

/* After WANT_READ / WANT_WRITE: wait for the socket. False on timeout or error. */
static bool wait_for(net_tls_t *tls, int want, int64_t deadline)
{
    int ready = net_wait(tls->sock, want == MBEDTLS_ERR_SSL_WANT_WRITE ? NET_WRITABLE : NET_READABLE,
                         ms_left(deadline));
    if (ready == 0) {
        net_set_error("timed out");
    }
    return ready > 0;
}

/* ---- Shared configuration ---------------------------------------------- */

/* A PEM file from storage, with its final 0. Caller frees. NULL if absent. */
static char *read_pem(const char *path, size_t *len_with_nul)
{
    long size = storage_size(path);
    char *pem = (size > 0) ? malloc((size_t)size + 1) : NULL;
    if (pem != NULL && !storage_read_text(path, pem, (size_t)size + 1)) {
        free(pem);
        pem = NULL;
    }
    if (pem != NULL) {
        *len_with_nul = (size_t)size + 1;
    }
    return pem;
}

static bool config_init(mbedtls_ssl_config *conf, int endpoint)
{
    if (psa_crypto_init() != PSA_SUCCESS) {
        net_set_error("crypto start-up failed");
        return false;
    }
    mbedtls_ssl_config_init(conf);
    if (mbedtls_ssl_config_defaults(conf, endpoint, MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        mbedtls_ssl_config_free(conf);
        net_set_error("out of memory");
        return false;
    }
#if CONFIG_MBEDTLS_DYNAMIC_BUFFER
    mbedtls_ssl_conf_ciphersuites(conf, net_tls_dynamic_suites());
#endif
    return true;
}

/* The functions below are called with s_lock held. */

static bool client_config(void)
{
    if (!s_conf_ready) {
        if (!config_init(&s_conf, MBEDTLS_SSL_IS_CLIENT)) {
            return false;
        }
        mbedtls_x509_crt_init(&s_ca);
        mbedtls_ssl_conf_authmode(&s_conf, MBEDTLS_SSL_VERIFY_REQUIRED);
        mbedtls_ssl_conf_ca_chain(&s_conf, &s_ca, NULL);
        s_conf_ready = true;
    }
    return true;
}

static bool load_ca(const char *pem, size_t len_with_nul)
{
    mbedtls_x509_crt_free(&s_ca);
    mbedtls_x509_crt_init(&s_ca);
    s_ca_loaded = mbedtls_x509_crt_parse(&s_ca, (const unsigned char *)pem, len_with_nul) == 0;
    if (!s_ca_loaded) {
        mbedtls_x509_crt_free(&s_ca);
        mbedtls_x509_crt_init(&s_ca);
        net_set_error("the root certificate is not valid PEM");
    }
    return s_ca_loaded;
}

static bool client_ready(void)
{
    if (!client_config()) {
        return false;
    }
    if (!s_ca_loaded) {
        size_t len;
        char *pem = read_pem(STORAGE_PATH_ROOT_CA, &len);
        if (pem == NULL) {
            net_set_error("no root certificate on the board (" STORAGE_PATH_ROOT_CA ")");
            return false;
        }
        bool ok = load_ca(pem, len);
        free(pem);
        return ok;
    }
    return true;
}

static bool load_server_cert(const char *cert, size_t cert_len, const char *key, size_t key_len)
{
    if (!s_srv_conf_ready) {
        if (!config_init(&s_srv_conf, MBEDTLS_SSL_IS_SERVER)) {
            return false;
        }
        mbedtls_x509_crt_init(&s_srv_cert);
        mbedtls_pk_init(&s_srv_key);
        s_srv_conf_ready = true;
    }
    mbedtls_x509_crt_free(&s_srv_cert);
    mbedtls_x509_crt_init(&s_srv_cert);
    mbedtls_pk_free(&s_srv_key);
    mbedtls_pk_init(&s_srv_key);
    s_srv_cert_loaded = false;
    if (mbedtls_x509_crt_parse(&s_srv_cert, (const unsigned char *)cert, cert_len) != 0) {
        net_set_error("the server certificate is not valid PEM");
    } else if (mbedtls_pk_parse_key(&s_srv_key, (const unsigned char *)key, key_len, NULL, 0) != 0) {
        net_set_error("the server key is not a valid PEM private key");
    } else if (mbedtls_ssl_conf_own_cert(&s_srv_conf, &s_srv_cert, &s_srv_key) != 0) {
        net_set_error("out of memory");
    } else {
        s_srv_cert_loaded = true;
    }
    return s_srv_cert_loaded;
}

static bool server_ready(void)
{
    if (s_srv_cert_loaded) {
        return true;
    }
    size_t cert_len = 0, key_len = 0;
    char *cert = read_pem(STORAGE_PATH_SERVER_CERT, &cert_len);
    char *key = read_pem(STORAGE_PATH_SERVER_KEY, &key_len);
    bool ok = false;
    if (cert == NULL || key == NULL) {
        net_set_error("no server certificate on the board (" STORAGE_PATH_SERVER_CERT ", "
                      STORAGE_PATH_SERVER_KEY ")");
    } else {
        ok = load_server_cert(cert, cert_len, key, key_len);
    }
    free(cert);
    free(key);
    return ok;
}

static bool lock_while_idle(void)
{
    osal_mutex_lock(s_lock, OSAL_WAIT_FOREVER);
    if (s_open_count > 0) {
        net_set_error("close all TLS connections before changing certificates");
        osal_mutex_unlock(s_lock);
        return false;
    }
    return true;
}

bool net_tls_set_ca_pem(const char *pem)
{
    if (pem == NULL) {
        net_set_error("bad argument");
        return false;
    }
    if (!lock_while_idle()) {
        return false;
    }
    bool ok = client_config() && load_ca(pem, strlen(pem) + 1);
    osal_mutex_unlock(s_lock);
    return ok;
}

bool net_tls_reload_ca(void)
{
    if (!lock_while_idle()) {
        return false;
    }
    s_ca_loaded = false;
    osal_mutex_unlock(s_lock);
    return true;
}

bool net_tls_set_server_cert_pem(const char *cert_pem, const char *key_pem)
{
    if (cert_pem == NULL || key_pem == NULL) {
        net_set_error("bad argument");
        return false;
    }
    if (!lock_while_idle()) {
        return false;
    }
    bool ok = load_server_cert(cert_pem, strlen(cert_pem) + 1, key_pem, strlen(key_pem) + 1);
    osal_mutex_unlock(s_lock);
    return ok;
}

int net_tls_open_count(void)
{
    return s_open_count;
}

/* ---- Connections ------------------------------------------------------- */

/* For an error of mbedTLS that has no words of its own here. */
static void explain_error(const char *what, int ret)
{
    if (ret == PSA_ERROR_INSUFFICIENT_MEMORY) {     /* mbedTLS's own "allocation failed" is the same number */
        net_set_error("out of memory");
    } else if (ret == MBEDTLS_ERR_SSL_BUFFER_TOO_SMALL) {
        net_set_error("a TLS record does not fit its buffer (CONFIG_MBEDTLS_DYNAMIC_BUFFER)");
    } else {
        net_set_errorf("%s failed (-0x%04X)", what, (unsigned)-ret);
    }
}

/* Turn a failed handshake into plain words. failed_allocs: the value of
 * s_failed_allocs when it began. */
static void explain_handshake_failure(net_tls_t *tls, int ret, bool is_client, unsigned failed_allocs)
{
    if (atomic_load(&s_failed_allocs) != failed_allocs) {
        net_set_error("out of memory");
        return;
    }
    /* Only a client checks a certificate. */
    uint32_t flags = is_client ? mbedtls_ssl_get_verify_result(&tls->ssl) : 0;
    if (flags != 0 && flags != 0xFFFFFFFFu) {
        if (flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED) {
            net_set_error("unknown certificate issuer");
        } else if (flags & MBEDTLS_X509_BADCERT_EXPIRED) {
            net_set_error("certificate expired");
        } else if (flags & MBEDTLS_X509_BADCERT_FUTURE) {
            net_set_error("certificate is not valid yet (is the clock right?)");
        } else if (flags & MBEDTLS_X509_BADCERT_CN_MISMATCH) {
            net_set_error("certificate is for a different host");
        } else {
            net_set_errorf("certificate rejected (flags 0x%lx)", (unsigned long)flags);
        }
    } else if (ret == MBEDTLS_ERR_SSL_CONN_EOF || ret == BIO_FAILED) {
        net_set_error("connection closed during the TLS handshake");
    } else if (ret == MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE && tls->alpn_list[0] != NULL &&
               tls->head[1] == MBEDTLS_SSL_ALERT_MSG_NO_APPLICATION_PROTOCOL) {
        /* The two bytes of the alert were the last that bio_recv() handed
         * over. Some servers (nginx) answer like this, others go on without
         * a protocol, see net_tls_open_alpn(). */
        net_set_errorf("the server does not speak %s on this port", tls->alpn_list[0]);
#if CONFIG_MBEDTLS_DYNAMIC_BUFFER
    } else if (ret == MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE && is_client &&
               tls->head[1] == MBEDTLS_SSL_ALERT_MSG_HANDSHAKE_FAILURE) {
        /* The usual answer of a server that wants none of the cipher suites
         * offered. With this option the ones with CBC are not among them
         * (net_tls_dynamic.c), so that is the first thing to look at. */
        net_set_error("the server refused the TLS handshake; it may need a CBC cipher suite, "
                      "which net_tls leaves out with CONFIG_MBEDTLS_DYNAMIC_BUFFER");
#endif
    } else if (ret == MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE) {
        net_set_error("the other side refused the TLS handshake");
    } else if (ret == MBEDTLS_ERR_SSL_INVALID_RECORD || ret == MBEDTLS_ERR_SSL_DECODE_ERROR ||
               ret == MBEDTLS_ERR_SSL_BAD_PROTOCOL_VERSION) {
        net_set_error("the other side does not speak TLS on this port");
    } else {
        explain_error("TLS handshake", ret);
    }
}

static void destroy(net_tls_t *tls)
{
    mbedtls_ssl_free(&tls->ssl);
    if (tls->alpn_conf != NULL) {
        mbedtls_ssl_config_free(tls->alpn_conf);
        free(tls->alpn_conf);
    }
    net_close(tls->sock);
    if (tls->counted) {
        osal_mutex_lock(s_lock, OSAL_WAIT_FOREVER);
        s_open_count--;
        osal_mutex_unlock(s_lock);
    }
    free(tls);
}

/* Wait for this side's turn, set up the session and shake hands.
 * host is NULL on the server side. Frees tls on failure. */
static net_tls_t *handshake(net_tls_t *tls, const char *host, int64_t deadline)
{
    osal_mutex_t turn = (host != NULL) ? s_client_turn : s_server_turn;
    if (!osal_mutex_lock(turn, ms_left(deadline))) {
        net_set_error("timed out");
        destroy(tls);
        return NULL;
    }

    /* The shared configuration and certificates: load them if this is the
     * first use, and count this session so they are not replaced under it. */
    osal_mutex_lock(s_lock, OSAL_WAIT_FOREVER);
    bool ok = (host != NULL) ? client_ready() : server_ready();
    const mbedtls_ssl_config *conf = (tls->alpn_conf != NULL) ? tls->alpn_conf
                                     : (host != NULL) ? &s_conf : &s_srv_conf;
    if (ok && (mbedtls_ssl_setup(&tls->ssl, conf) != 0 ||
               (host != NULL && mbedtls_ssl_set_hostname(&tls->ssl, host) != 0))) {
        net_set_error("out of memory");
        ok = false;
    }
    if (ok) {
        s_open_count++;
        tls->counted = true;
    }
    osal_mutex_unlock(s_lock);

    if (ok) {
        unsigned failed_allocs = atomic_load(&s_failed_allocs);
        mbedtls_ssl_set_bio(&tls->ssl, tls, bio_send, bio_recv, NULL);
        for (;;) {
            int ret = mbedtls_ssl_handshake(&tls->ssl);
            if (ret == 0) {
                break;
            }
            if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
                if (wait_for(tls, ret, deadline)) {
                    continue;
                }
            } else {
                explain_handshake_failure(tls, ret, host != NULL, failed_allocs);
            }
            ok = false;
            break;
        }
    }
    osal_mutex_unlock(turn);

    if (!ok) {
        destroy(tls);
        return NULL;
    }
    return tls;
}

static net_tls_t *session_new(net_sock_t sock)
{
    net_tls_t *tls = (sock != NET_SOCK_INVALID) ? calloc(1, sizeof(*tls)) : NULL;
    if (tls == NULL) {
        if (sock != NET_SOCK_INVALID) {
            net_set_error("out of memory");
            net_close(sock);
        }
        return NULL;
    }
    mbedtls_ssl_init(&tls->ssl);
    tls->sock = sock;
    return tls;
}

net_tls_t *net_tls_open(const char *host, uint16_t port, uint32_t timeout_ms)
{
    int64_t deadline = now_ms() + timeout_ms;
    if (host == NULL) {
        net_set_error("bad argument");
        return NULL;
    }
    if (time(NULL) < EARLIEST_VALID_TIME) {
        net_set_error("the clock is not set, so certificates cannot be checked (call net_time_sync)");
        return NULL;
    }
    net_tls_t *tls = session_new(net_tcp_connect(host, port, timeout_ms));
    return (tls != NULL) ? handshake(tls, host, deadline) : NULL;
}

net_tls_t *net_tls_open_alpn(const char *host, uint16_t port, const char *protocol, uint32_t timeout_ms)
{
#if defined(MBEDTLS_SSL_ALPN)
    int64_t deadline = now_ms() + timeout_ms;
    if (host == NULL || protocol == NULL || protocol[0] == '\0') {
        net_set_error("bad argument");
        return NULL;
    }
    if (time(NULL) < EARLIEST_VALID_TIME) {
        net_set_error("the clock is not set, so certificates cannot be checked (call net_time_sync)");
        return NULL;
    }
    net_tls_t *tls = session_new(net_tcp_connect(host, port, timeout_ms));
    if (tls == NULL) {
        return NULL;
    }
    /* The same rules as the shared client configuration, plus the protocol.
     * s_ca is filled in by handshake() before it is used. */
    tls->alpn_list[0] = protocol;
    tls->alpn_conf = malloc(sizeof(*tls->alpn_conf));
    if (tls->alpn_conf == NULL) {
        net_set_error("out of memory");
        destroy(tls);
        return NULL;
    }
    if (!config_init(tls->alpn_conf, MBEDTLS_SSL_IS_CLIENT)) {
        free(tls->alpn_conf);       /* config_init() left nothing to free in it */
        tls->alpn_conf = NULL;
        destroy(tls);
        return NULL;
    }
    mbedtls_ssl_conf_authmode(tls->alpn_conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(tls->alpn_conf, &s_ca, NULL);
    if (mbedtls_ssl_conf_alpn_protocols(tls->alpn_conf, tls->alpn_list) != 0) {
        net_set_error("bad argument");
        destroy(tls);
        return NULL;
    }

    tls = handshake(tls, host, deadline);
    if (tls != NULL) {
        const char *chosen = mbedtls_ssl_get_alpn_protocol(&tls->ssl);
        if (chosen == NULL || strcmp(chosen, protocol) != 0) {
            net_set_errorf("the server does not speak %s on this port", protocol);
            net_tls_close(tls);
            return NULL;
        }
    }
    return tls;
#else
    (void)host; (void)port; (void)protocol; (void)timeout_ms;
    net_set_error("this build has no ALPN support (CONFIG_MBEDTLS_SSL_ALPN)");
    return NULL;
#endif
}

net_tls_t *net_tls_accept(net_sock_t sock, uint32_t timeout_ms)
{
    int64_t deadline = now_ms() + timeout_ms;
    if (sock == NET_SOCK_INVALID) {
        net_set_error("bad argument");
        return NULL;
    }
    net_tls_t *tls = session_new(sock);
    return (tls != NULL) ? handshake(tls, NULL, deadline) : NULL;
}

int net_tls_send_some(net_tls_t *tls, const void *data, size_t len)
{
    if (tls == NULL || data == NULL || len == 0) {
        net_set_error("bad argument");
        return NET_ERROR;
    }
    /* Writes at most one TLS record (4 KB by default). */
    int ret = mbedtls_ssl_write(&tls->ssl, data, len);
    if (ret > 0) {
        return ret;
    }
    if (ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
        return 0;
    }
    explain_error("TLS send", ret);
    return NET_ERROR;
}

bool net_tls_send(net_tls_t *tls, const void *data, size_t len, uint32_t timeout_ms)
{
    const unsigned char *p = data;
    int64_t deadline = now_ms() + timeout_ms;
    if (tls == NULL || (data == NULL && len > 0)) {
        net_set_error("bad argument");
        return false;
    }
    while (len > 0) {
        int n = net_tls_send_some(tls, p, len);
        if (n < 0 || (n == 0 && !wait_for(tls, MBEDTLS_ERR_SSL_WANT_WRITE, deadline))) {
            return false;
        }
        p += n;
        len -= (size_t)n;
    }
    return true;
}

int net_tls_recv(net_tls_t *tls, void *buf, size_t cap, uint32_t timeout_ms)
{
    int64_t deadline = now_ms() + timeout_ms;
    if (tls == NULL || buf == NULL || cap == 0) {
        net_set_error("bad argument");
        return NET_ERROR;
    }
    for (;;) {
        int ret = mbedtls_ssl_read(&tls->ssl, buf, cap);
        if (ret > 0) {
            return ret;
        }
        if (ret == 0 || ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || ret == MBEDTLS_ERR_SSL_CONN_EOF) {
            return NET_CLOSED;
        }
        if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
            int ready = net_wait(tls->sock, ret == MBEDTLS_ERR_SSL_WANT_WRITE ? NET_WRITABLE : NET_READABLE,
                                 ms_left(deadline));
            if (ready > 0) {
                continue;
            }
            if (ready == 0) {
                net_set_error("timed out");
                return NET_TIMEOUT;
            }
            return NET_ERROR;
        }
#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
        if (ret == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
            continue;       /* TLS 1.3 housekeeping, not data */
        }
#endif
        explain_error("TLS receive", ret);
        return NET_ERROR;
    }
}

int net_tls_wait(net_tls_t *tls, int what, uint32_t timeout_ms)
{
    if (tls == NULL) {
        net_set_error("bad argument");
        return -1;
    }
    return net_wait(tls->sock, what, timeout_ms);
}

void net_tls_close(net_tls_t *tls)
{
    if (tls == NULL) {
        return;
    }
    mbedtls_ssl_close_notify(&tls->ssl);    /* best effort; the socket does not block */
    destroy(tls);
}
