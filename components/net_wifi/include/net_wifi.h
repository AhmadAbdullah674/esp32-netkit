/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * net_wifi - join a Wi-Fi network and stay joined.
 *
 * Credentials are kept in storage (settings "wifi.ssid" and "wifi.pass"),
 * never in source code. Call storage_mount() first.
 *
 * Accepted networks: WPA2-Personal and WPA3-Personal. Open, WEP and WPA1
 * networks are refused. 2.4 GHz only (the ESP32 has no 5 GHz radio).
 *
 * After net_wifi_start() the connection is kept up in the background: a
 * lost connection is retried after 1, 2, 4 ... up to 30 seconds, for ever.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NET_WIFI_SSID_MAX  32   /* characters */
#define NET_WIFI_PASS_MIN  8
#define NET_WIFI_PASS_MAX  63

typedef enum {
    NET_WIFI_STOPPED,       /* radio off */
    NET_WIFI_CONNECTING,    /* joining, or waiting for an IP address */
    NET_WIFI_CONNECTED,     /* joined and has an IP address */
    NET_WIFI_RETRY_WAIT,    /* last attempt failed; waiting before the next one */
} net_wifi_state_t;

typedef struct {
    char ssid[NET_WIFI_SSID_MAX + 1];
    char ip[16];
    char gateway[16];
    char security[16];      /* "WPA2", "WPA3", "WPA2/WPA3", ... */
    int rssi;               /* signal strength in dBm; -50 is strong, -80 is weak */
    int channel;
    uint8_t mac[6];         /* the address this board is using on the network */
} net_wifi_info_t;

/* ---- Credentials ------------------------------------------------------ */

/* Check and store. Returns false for a name of 0 or more than 32 characters,
 * a password outside 8..63 characters, or a storage failure. */
bool net_wifi_set_credentials(const char *ssid, const char *password);
bool net_wifi_has_credentials(void);
bool net_wifi_clear_credentials(void);

/* ---- MAC address ------------------------------------------------------ */

/*
 * Which hardware address the board shows to the network. Stored on the
 * board; takes effect at the next net_wifi_start(). Accepted values:
 *
 *   "private"            a random address made once and then kept (default).
 *                        The factory address stays hidden, and the router
 *                        still sees one stable device.
 *   "random"             a new random address at every start. The router
 *                        sees a new device each time and gives a new IP.
 *   "factory"            the address burned into the chip.
 *   "aa:bb:cc:dd:ee:ff"  this exact address. The first byte must be even
 *                        (an odd first byte is a group address).
 *
 * Returns false for anything else, or on a storage failure.
 */
bool net_wifi_set_mac_mode(const char *mode);

/* The stored mode text; "private" when nothing was stored. */
void net_wifi_get_mac_mode(char *mode, size_t cap);

/* Forget the private address, so the next start makes a new one. */
bool net_wifi_new_private_mac(void);

/* ---- Connection ------------------------------------------------------- */

/* Start with the stored credentials. Returns at once; false if there are
 * no credentials or the radio could not be started. */
bool net_wifi_start(void);

/* Start with the given credentials without storing them. */
bool net_wifi_start_with(const char *ssid, const char *password);

/* Turn the radio off. */
void net_wifi_stop(void);

/* Block until connected. Returns false after timeout_ms. */
bool net_wifi_wait_connected(uint32_t timeout_ms);

/* net_wifi_start() + net_wifi_wait_connected() in one call. */
bool net_wifi_connect(uint32_t timeout_ms);

net_wifi_state_t net_wifi_state(void);
bool net_wifi_is_connected(void);

/* Details of the current connection. Returns false when not connected. */
bool net_wifi_get_info(net_wifi_info_t *info);

/* Why the last attempt failed, in plain words, e.g. "wrong password".
 * Empty text when there was no failure since the last start. */
const char *net_wifi_last_error(void);

/* How many times the connection was lost or an attempt failed since start. */
uint32_t net_wifi_failure_count(void);

#ifdef __cplusplus
}
#endif
