/* Shared by the live tests: where the computer's test servers are. */
#pragma once

#include <stdint.h>

/* Ports of tools/echo_server.py and tools/test_server.py, counted from the
 * setting test.port (7777). */
enum {
    LIVE_ECHO = 0,          /* TCP and UDP echo */
    LIVE_HTTP = 4,          /* http:// and ws:// */
    LIVE_HTTPS = 5,         /* https:// and wss://, good certificate */
    LIVE_WRONG_ISSUER = 6,  /* certificate signed by a root the board does not trust */
    LIVE_WRONG_HOST = 7,    /* certificate for another host */
    LIVE_EXPIRED = 8,       /* certificate expired */
};

/* Write "scheme://<computer>:<port><path>" into url. Fails the test if the
 * computer's address is not stored on the board. */
void live_url(char *url, size_t cap, const char *scheme, int port_offset, const char *path);

/* Set the clock (once) and store the test certificates on the board, as
 * TLS needs them. Fails the test if the time cannot be fetched. */
void live_need_tls(void);

/* Byte i of the test pattern (the same as pattern() in tools/test_server.py). */
static inline uint8_t live_pattern(size_t i)
{
    return (uint8_t)(i * 7 + (i >> 8));
}
