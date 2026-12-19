/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* net_wifi implementation on the ESP-IDF Wi-Fi driver (station mode). */

#include "net_wifi.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_event.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "net_socket.h"
#include "nvs_flash.h"
#include "storage.h"

#define BIT_CONNECTED    BIT0
#define RETRY_FIRST_MS   1000
#define RETRY_MAX_MS     30000

static EventGroupHandle_t s_events;
static esp_netif_t *s_netif;
static esp_timer_handle_t s_retry_timer;
static bool s_driver_ready;
static volatile bool s_wanted;              /* true between start and stop */
static volatile net_wifi_state_t s_state = NET_WIFI_STOPPED;
static volatile uint32_t s_failures;
static uint32_t s_retry_ms;
static const char *s_last_error = "";
static char s_error_buf[40];

static bool valid_credentials(const char *ssid, const char *password)
{
    if (ssid == NULL || password == NULL) {
        return false;
    }
    size_t ssid_len = strlen(ssid), pass_len = strlen(password);
    return ssid_len >= 1 && ssid_len <= NET_WIFI_SSID_MAX &&
           pass_len >= NET_WIFI_PASS_MIN && pass_len <= NET_WIFI_PASS_MAX;
}

static const char *reason_text(uint8_t reason)
{
    switch (reason) {
    case WIFI_REASON_NO_AP_FOUND:
        return "network not found";
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
        return "network found, but its security is not WPA2 or WPA3";
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
        return "network found, but the signal is too weak";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
        return "wrong password";
    case WIFI_REASON_BEACON_TIMEOUT:
        return "connection lost (access point out of range or switched off)";
    case WIFI_REASON_ASSOC_LEAVE:
        return "disconnected by this device";
    default:
        snprintf(s_error_buf, sizeof(s_error_buf), "disconnected (reason code %u)", reason);
        return s_error_buf;
    }
}

static void retry_timer_cb(void *arg)
{
    (void)arg;
    if (s_wanted) {
        s_state = NET_WIFI_CONNECTING;
        esp_wifi_connect();
    }
}

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    if (id == WIFI_EVENT_STA_START) {
        if (s_wanted) {
            s_state = NET_WIFI_CONNECTING;
            esp_wifi_connect();
        }
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_events, BIT_CONNECTED);
        if (!s_wanted) {
            s_state = NET_WIFI_STOPPED;
            return;
        }
        const wifi_event_sta_disconnected_t *event = data;
        s_last_error = reason_text(event->reason);
        s_failures++;
        s_state = NET_WIFI_RETRY_WAIT;
        esp_timer_stop(s_retry_timer);
        esp_timer_start_once(s_retry_timer, (uint64_t)s_retry_ms * 1000);
        s_retry_ms = (s_retry_ms * 2 > RETRY_MAX_MS) ? RETRY_MAX_MS : s_retry_ms * 2;
    }
}

static void on_ip_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    (void)data;
    if (id == IP_EVENT_STA_GOT_IP) {
        s_retry_ms = RETRY_FIRST_MS;
        s_state = NET_WIFI_CONNECTED;
        xEventGroupSetBits(s_events, BIT_CONNECTED);
    } else if (id == IP_EVENT_STA_LOST_IP) {
        xEventGroupClearBits(s_events, BIT_CONNECTED);
        if (s_state == NET_WIFI_CONNECTED) {
            s_state = NET_WIFI_CONNECTING;
        }
    }
}

/* One-time driver setup. The Wi-Fi driver keeps its radio calibration in NVS. */
static bool driver_init(void)
{
    if (s_driver_ready) {
        return true;
    }

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        return false;
    }

    if (!net_stack_init()) {
        return false;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {   /* INVALID_STATE: already created */
        return false;
    }

    s_events = xEventGroupCreate();
    s_netif = esp_netif_create_default_wifi_sta();
    if (s_events == NULL || s_netif == NULL) {
        return false;
    }

    const esp_timer_create_args_t timer_args = { .callback = retry_timer_cb, .name = "wifi_retry" };
    if (esp_timer_create(&timer_args, &s_retry_timer) != ESP_OK) {
        return false;
    }

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    if (esp_wifi_init(&init) != ESP_OK) {
        return false;
    }
    /* Credentials live in our storage; the driver must not keep its own copy. */
    esp_wifi_set_storage(WIFI_STORAGE_RAM);

    if (esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL, NULL) != ESP_OK ||
        esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID, on_ip_event, NULL, NULL) != ESP_OK) {
        return false;
    }

    s_driver_ready = true;
    return true;
}

/* ---- Credentials ------------------------------------------------------ */

bool net_wifi_set_credentials(const char *ssid, const char *password)
{
    return valid_credentials(ssid, password) &&
           storage_kv_set(STORAGE_KEY_WIFI_SSID, ssid) &&
           storage_kv_set(STORAGE_KEY_WIFI_PASS, password);
}

bool net_wifi_has_credentials(void)
{
    char ssid[NET_WIFI_SSID_MAX + 1], pass[NET_WIFI_PASS_MAX + 1];
    bool ok = storage_kv_get(STORAGE_KEY_WIFI_SSID, ssid, sizeof(ssid)) &&
              storage_kv_get(STORAGE_KEY_WIFI_PASS, pass, sizeof(pass)) &&
              valid_credentials(ssid, pass);
    memset(pass, 0, sizeof(pass));
    return ok;
}

bool net_wifi_clear_credentials(void)
{
    bool a = storage_kv_remove(STORAGE_KEY_WIFI_SSID);
    bool b = storage_kv_remove(STORAGE_KEY_WIFI_PASS);
    return a && b;
}

/* ---- MAC address ------------------------------------------------------ */

#define KEY_MAC_MODE     "wifi.mac"           /* private | random | factory | aa:bb:cc:dd:ee:ff */
#define KEY_MAC_PRIVATE  "wifi.mac.private"   /* the generated private address */
#define MAC_TEXT_LEN     18                   /* "aa:bb:cc:dd:ee:ff" + 0 */

/* Parse "aa:bb:cc:dd:ee:ff". Only single-device (unicast), non-zero addresses pass. */
static bool parse_mac(const char *text, uint8_t mac[6])
{
    unsigned b[6];
    char extra;
    if (text == NULL || strlen(text) != MAC_TEXT_LEN - 1 ||
        sscanf(text, "%2x:%2x:%2x:%2x:%2x:%2x%c", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5], &extra) != 6) {
        return false;
    }
    unsigned any = 0;
    for (int i = 0; i < 6; i++) {
        mac[i] = (uint8_t)b[i];
        any |= b[i];
    }
    return any != 0 && (mac[0] & 0x01) == 0;
}

static void format_mac(const uint8_t mac[6], char text[MAC_TEXT_LEN])
{
    snprintf(text, MAC_TEXT_LEN, "%02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

/* Random address marked "locally administered" (not a manufacturer's) and unicast. */
static void random_mac(uint8_t mac[6])
{
    esp_fill_random(mac, 6);
    mac[0] = (uint8_t)((mac[0] & 0xFC) | 0x02);
}

bool net_wifi_set_mac_mode(const char *mode)
{
    uint8_t mac[6];
    if (mode == NULL) {
        return false;
    }
    bool known = strcmp(mode, "private") == 0 || strcmp(mode, "random") == 0 ||
                 strcmp(mode, "factory") == 0 || parse_mac(mode, mac);
    return known && storage_kv_set(KEY_MAC_MODE, mode);
}

void net_wifi_get_mac_mode(char *mode, size_t cap)
{
    if (mode == NULL || cap == 0) {
        return;
    }
    if (!storage_kv_get(KEY_MAC_MODE, mode, cap)) {
        snprintf(mode, cap, "private");
    }
}

bool net_wifi_new_private_mac(void)
{
    return storage_kv_remove(KEY_MAC_PRIVATE);
}

/* Set the station address for this start, following the stored mode.
 * Call after esp_wifi_set_mode() and before esp_wifi_start(). */
static bool apply_mac(void)
{
    char mode[MAC_TEXT_LEN], text[MAC_TEXT_LEN];
    uint8_t mac[6];
    net_wifi_get_mac_mode(mode, sizeof(mode));

    if (strcmp(mode, "factory") == 0) {
        if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) {
            return false;
        }
    } else if (strcmp(mode, "random") == 0) {
        random_mac(mac);
    } else if (parse_mac(mode, mac)) {
        /* custom address, already in mac */
    } else {
        /* "private", and the fallback for an unreadable setting */
        if (!storage_kv_get(KEY_MAC_PRIVATE, text, sizeof(text)) || !parse_mac(text, mac)) {
            random_mac(mac);
            format_mac(mac, text);
            storage_kv_set(KEY_MAC_PRIVATE, text);
        }
    }
    return esp_wifi_set_mac(WIFI_IF_STA, mac) == ESP_OK;
}

/* ---- Connection ------------------------------------------------------- */

bool net_wifi_start_with(const char *ssid, const char *password)
{
    if (!valid_credentials(ssid, password) || !driver_init()) {
        return false;
    }
    if (s_wanted) {
        net_wifi_stop();
    }

    wifi_config_t config = { 0 };
    memcpy(config.sta.ssid, ssid, strlen(ssid));
    memcpy(config.sta.password, password, strlen(password));
    config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;     /* refuse open, WEP, WPA1 */
    config.sta.pmf_cfg.capable = true;                      /* needed for WPA3 */
    config.sta.pmf_cfg.required = false;
    config.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;

    s_last_error = "";
    s_failures = 0;
    s_retry_ms = RETRY_FIRST_MS;
    xEventGroupClearBits(s_events, BIT_CONNECTED);
    s_wanted = true;
    s_state = NET_WIFI_CONNECTING;

    bool ok = esp_wifi_set_mode(WIFI_MODE_STA) == ESP_OK &&
              apply_mac() &&
              esp_wifi_set_config(WIFI_IF_STA, &config) == ESP_OK &&
              esp_wifi_start() == ESP_OK;
    memset(&config, 0, sizeof(config));
    if (!ok) {
        s_wanted = false;
        s_state = NET_WIFI_STOPPED;
    }
    return ok;
}

bool net_wifi_start(void)
{
    char ssid[NET_WIFI_SSID_MAX + 1], pass[NET_WIFI_PASS_MAX + 1];
    if (!storage_kv_get(STORAGE_KEY_WIFI_SSID, ssid, sizeof(ssid)) ||
        !storage_kv_get(STORAGE_KEY_WIFI_PASS, pass, sizeof(pass))) {
        return false;
    }
    bool ok = net_wifi_start_with(ssid, pass);
    memset(pass, 0, sizeof(pass));
    return ok;
}

void net_wifi_stop(void)
{
    if (!s_driver_ready) {
        return;
    }
    s_wanted = false;
    esp_timer_stop(s_retry_timer);
    esp_wifi_stop();
    xEventGroupClearBits(s_events, BIT_CONNECTED);
    s_state = NET_WIFI_STOPPED;
}

bool net_wifi_wait_connected(uint32_t timeout_ms)
{
    if (!s_driver_ready) {
        return false;
    }
    TickType_t ticks = (timeout_ms == UINT32_MAX) ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return (xEventGroupWaitBits(s_events, BIT_CONNECTED, pdFALSE, pdTRUE, ticks) & BIT_CONNECTED) != 0;
}

bool net_wifi_connect(uint32_t timeout_ms)
{
    return net_wifi_start() && net_wifi_wait_connected(timeout_ms);
}

net_wifi_state_t net_wifi_state(void)
{
    return s_state;
}

bool net_wifi_is_connected(void)
{
    return s_state == NET_WIFI_CONNECTED;
}

static const char *security_text(wifi_auth_mode_t mode)
{
    switch (mode) {
    case WIFI_AUTH_WPA2_PSK:      return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK:  return "WPA/WPA2";
    case WIFI_AUTH_WPA3_PSK:      return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK: return "WPA2/WPA3";
    default:                      return "other";
    }
}

bool net_wifi_get_info(net_wifi_info_t *info)
{
    wifi_ap_record_t ap;
    esp_netif_ip_info_t ip;
    if (info == NULL || !net_wifi_is_connected() ||
        esp_wifi_sta_get_ap_info(&ap) != ESP_OK ||
        esp_netif_get_ip_info(s_netif, &ip) != ESP_OK) {
        return false;
    }
    memset(info, 0, sizeof(*info));
    snprintf(info->ssid, sizeof(info->ssid), "%s", (const char *)ap.ssid);
    snprintf(info->ip, sizeof(info->ip), IPSTR, IP2STR(&ip.ip));
    snprintf(info->gateway, sizeof(info->gateway), IPSTR, IP2STR(&ip.gw));
    snprintf(info->security, sizeof(info->security), "%s", security_text(ap.authmode));
    info->rssi = ap.rssi;
    info->channel = ap.primary;
    esp_wifi_get_mac(WIFI_IF_STA, info->mac);
    return true;
}

const char *net_wifi_last_error(void)
{
    return s_last_error;
}

uint32_t net_wifi_failure_count(void)
{
    return s_failures;
}
