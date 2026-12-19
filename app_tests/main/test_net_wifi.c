/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* On-device tests for components/net_wifi.
 *
 * The connection tests need real credentials stored on the board:
 *     ./run.sh 04_wifi wifi-set        (reads wifi-cred.txt)
 * Without them those tests are reported as ignored, not failed. */

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "net_wifi.h"
#include "osal.h"
#include "storage.h"
#include "unity.h"

#define CONNECT_TIMEOUT_MS  30000

static void need_credentials(void)
{
    TEST_ASSERT_TRUE(storage_mount());
    if (!net_wifi_has_credentials()) {
        TEST_IGNORE_MESSAGE("no Wi-Fi credentials on the board; run: ./run.sh 04_wifi wifi-set");
    }
}

TEST_CASE("wifi: bad credentials are rejected before anything is stored", "[net_wifi]")
{
    char long_ssid[NET_WIFI_SSID_MAX + 2], long_pass[NET_WIFI_PASS_MAX + 2];
    memset(long_ssid, 's', sizeof(long_ssid) - 1);
    long_ssid[sizeof(long_ssid) - 1] = '\0';
    memset(long_pass, 'p', sizeof(long_pass) - 1);
    long_pass[sizeof(long_pass) - 1] = '\0';

    TEST_ASSERT_FALSE(net_wifi_set_credentials("", "password123"));
    TEST_ASSERT_FALSE(net_wifi_set_credentials(long_ssid, "password123"));
    TEST_ASSERT_FALSE(net_wifi_set_credentials("net", "short"));        /* under 8 */
    TEST_ASSERT_FALSE(net_wifi_set_credentials("net", ""));             /* open network */
    TEST_ASSERT_FALSE(net_wifi_set_credentials("net", long_pass));
    TEST_ASSERT_FALSE(net_wifi_set_credentials(NULL, "password123"));
    TEST_ASSERT_FALSE(net_wifi_set_credentials("net", NULL));
    TEST_ASSERT_FALSE(net_wifi_start_with("net", "short"));
}

TEST_CASE("wifi: stopped state before start", "[net_wifi]")
{
    net_wifi_info_t info;
    net_wifi_stop();
    TEST_ASSERT_EQUAL_INT(NET_WIFI_STOPPED, net_wifi_state());
    TEST_ASSERT_FALSE(net_wifi_is_connected());
    TEST_ASSERT_FALSE(net_wifi_get_info(&info));
}

TEST_CASE("wifi: connects with the stored credentials and gets an address", "[net_wifi]")
{
    need_credentials();
    net_wifi_info_t info;
    size_t heap_before = heap_caps_get_free_size(MALLOC_CAP_8BIT);

    uint64_t start = osal_time_ms();
    TEST_ASSERT_TRUE(net_wifi_start());
    TEST_ASSERT_TRUE_MESSAGE(net_wifi_wait_connected(CONNECT_TIMEOUT_MS), net_wifi_last_error());
    printf("connected in %u ms after %u failed attempts\n",
           (unsigned)(osal_time_ms() - start), (unsigned)net_wifi_failure_count());

    TEST_ASSERT_EQUAL_INT(NET_WIFI_CONNECTED, net_wifi_state());
    TEST_ASSERT_TRUE(net_wifi_get_info(&info));
    TEST_ASSERT_NOT_EQUAL(0, strlen(info.ssid));
    TEST_ASSERT_NOT_EQUAL(0, strcmp(info.ip, "0.0.0.0"));
    TEST_ASSERT_NOT_EQUAL(0, strcmp(info.gateway, "0.0.0.0"));
    TEST_ASSERT_TRUE(info.rssi < 0 && info.rssi > -100);
    TEST_ASSERT_TRUE(info.channel >= 1 && info.channel <= 14);
    TEST_ASSERT_TRUE(strncmp(info.security, "WPA", 3) == 0);
    printf("security %s, channel %d, signal %d dBm\n", info.security, info.channel, info.rssi);

    size_t heap_after = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    printf("heap: %u free before Wi-Fi, %u connected, largest block %u\n",
           (unsigned)heap_before, (unsigned)heap_after,
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}

TEST_CASE("wifi: stop disconnects, start connects again", "[net_wifi]")
{
    need_credentials();
    net_wifi_stop();
    TEST_ASSERT_EQUAL_INT(NET_WIFI_STOPPED, net_wifi_state());
    TEST_ASSERT_FALSE(net_wifi_wait_connected(200));

    uint64_t start = osal_time_ms();
    TEST_ASSERT_TRUE(net_wifi_connect(CONNECT_TIMEOUT_MS));
    printf("reconnected in %u ms\n", (unsigned)(osal_time_ms() - start));
    TEST_ASSERT_TRUE(net_wifi_is_connected());
}

TEST_CASE("wifi: a wrong password is reported and does not connect", "[net_wifi]")
{
    need_credentials();
    char ssid[NET_WIFI_SSID_MAX + 1];
    TEST_ASSERT_TRUE(storage_kv_get(STORAGE_KEY_WIFI_SSID, ssid, sizeof(ssid)));

    TEST_ASSERT_TRUE(net_wifi_start_with(ssid, "definitely-the-wrong-password"));
    TEST_ASSERT_FALSE(net_wifi_wait_connected(12000));
    printf("reported: %s (failed attempts: %u)\n", net_wifi_last_error(), (unsigned)net_wifi_failure_count());
    TEST_ASSERT_GREATER_THAN_UINT32(0, net_wifi_failure_count());
    TEST_ASSERT_EQUAL_STRING("wrong password", net_wifi_last_error());
    net_wifi_stop();
}

TEST_CASE("wifi: an unknown network is reported", "[net_wifi]")
{
    TEST_ASSERT_TRUE(storage_mount());
    TEST_ASSERT_TRUE(net_wifi_start_with("esp32-netkit-no-such-network", "password123"));
    TEST_ASSERT_FALSE(net_wifi_wait_connected(8000));
    printf("reported: %s\n", net_wifi_last_error());
    TEST_ASSERT_EQUAL_STRING("network not found", net_wifi_last_error());
    net_wifi_stop();
}

TEST_CASE("wifi: recovers with the right credentials after failures", "[net_wifi]")
{
    need_credentials();
    TEST_ASSERT_TRUE_MESSAGE(net_wifi_connect(CONNECT_TIMEOUT_MS), net_wifi_last_error());
    TEST_ASSERT_EQUAL_STRING("", net_wifi_last_error());
    net_wifi_stop();
    TEST_ASSERT_EQUAL_INT(NET_WIFI_STOPPED, net_wifi_state());
}

/* ---- MAC address ------------------------------------------------------ */

TEST_CASE("wifi mac: only known modes and valid addresses are accepted", "[net_wifi]")
{
    TEST_ASSERT_TRUE(storage_mount());
    char saved[18], now[18];
    net_wifi_get_mac_mode(saved, sizeof(saved));

    TEST_ASSERT_FALSE(net_wifi_set_mac_mode("bogus"));
    TEST_ASSERT_FALSE(net_wifi_set_mac_mode(""));
    TEST_ASSERT_FALSE(net_wifi_set_mac_mode(NULL));
    TEST_ASSERT_FALSE(net_wifi_set_mac_mode("01:22:33:44:55:66"));     /* odd first byte: group address */
    TEST_ASSERT_FALSE(net_wifi_set_mac_mode("00:00:00:00:00:00"));
    TEST_ASSERT_FALSE(net_wifi_set_mac_mode("02:22:33:44:55"));        /* too short */
    TEST_ASSERT_FALSE(net_wifi_set_mac_mode("02:22:33:44:55:6g"));
    TEST_ASSERT_FALSE(net_wifi_set_mac_mode("02:22:33:44:55:66:77"));

    /* A refused value leaves the stored mode alone. */
    net_wifi_get_mac_mode(now, sizeof(now));
    TEST_ASSERT_EQUAL_STRING(saved, now);
}

/* Connect and return the address in use. */
static void connect_and_get_mac(uint8_t mac[6])
{
    net_wifi_info_t info;
    net_wifi_stop();
    TEST_ASSERT_TRUE_MESSAGE(net_wifi_connect(CONNECT_TIMEOUT_MS), net_wifi_last_error());
    TEST_ASSERT_TRUE(net_wifi_get_info(&info));
    memcpy(mac, info.mac, 6);
}

TEST_CASE("wifi mac: each mode puts the right address on the network", "[net_wifi]")
{
    need_credentials();
    char saved[18];
    uint8_t factory[6], a[6], b[6];
    const uint8_t custom[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
    net_wifi_get_mac_mode(saved, sizeof(saved));

    /* factory: the manufacturer's address (not marked "locally administered") */
    TEST_ASSERT_TRUE(net_wifi_set_mac_mode("factory"));
    connect_and_get_mac(factory);
    TEST_ASSERT_EQUAL_HEX8(0x00, factory[0] & 0x03);

    /* private: random, marked local, and the same at the next start */
    TEST_ASSERT_TRUE(net_wifi_set_mac_mode("private"));
    connect_and_get_mac(a);
    connect_and_get_mac(b);
    TEST_ASSERT_EQUAL_HEX8(0x02, a[0] & 0x03);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(a, b, 6);
    TEST_ASSERT_NOT_EQUAL(0, memcmp(a, factory, 6));

    /* a new private address on request */
    TEST_ASSERT_TRUE(net_wifi_new_private_mac());
    connect_and_get_mac(b);
    TEST_ASSERT_NOT_EQUAL(0, memcmp(a, b, 6));
    TEST_ASSERT_TRUE(net_wifi_new_private_mac());      /* do not keep the test's address */

    /* random: different at every start */
    TEST_ASSERT_TRUE(net_wifi_set_mac_mode("random"));
    connect_and_get_mac(a);
    connect_and_get_mac(b);
    TEST_ASSERT_EQUAL_HEX8(0x02, a[0] & 0x03);
    TEST_ASSERT_NOT_EQUAL(0, memcmp(a, b, 6));

    /* custom: exactly the address given */
    TEST_ASSERT_TRUE(net_wifi_set_mac_mode("02:11:22:33:44:55"));
    connect_and_get_mac(a);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(custom, a, 6);

    net_wifi_stop();
    TEST_ASSERT_TRUE(net_wifi_set_mac_mode(saved));
}
