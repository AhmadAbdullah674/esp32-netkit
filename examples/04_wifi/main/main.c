/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * 04_wifi - join a Wi-Fi network and stay joined.
 *
 * First boot: asks for the network name and password on the serial console
 * and stores them. Later boots connect straight away.
 * Switch your access point off and on to watch the automatic reconnect.
 */
#include <stdio.h>

#include "diag.h"
#include "net_provision.h"
#include "net_wifi.h"
#include "osal.h"
#include "storage.h"

static void print_status(void)
{
    net_wifi_info_t info;
    if (net_wifi_get_info(&info)) {
        char mac_mode[18];
        net_wifi_get_mac_mode(mac_mode, sizeof(mac_mode));
        printf("WIFI CONNECTED to \"%s\" (%s): ip %s, gateway %s, channel %d, signal %d dBm\n",
               info.ssid, info.security, info.ip, info.gateway, info.channel, info.rssi);
        printf("  MAC address in use: %02x:%02x:%02x:%02x:%02x:%02x (mode: %s)\n",
               info.mac[0], info.mac[1], info.mac[2], info.mac[3], info.mac[4], info.mac[5], mac_mode);
    } else {
        printf("WIFI NOT CONNECTED: %s (failed attempts: %u)\n",
               net_wifi_last_error(), (unsigned)net_wifi_failure_count());
    }
}

void app_main(void)
{
    if (!storage_mount()) {
        printf("storage: mount failed\n");
        return;
    }
    net_provision_serial(3000);

    printf("before Wi-Fi:\n");
    diag_print();

    uint64_t start = osal_time_ms();
    if (!net_wifi_start()) {
        printf("could not start Wi-Fi\n");
        return;
    }
    if (net_wifi_wait_connected(30000)) {
        printf("connected in %u ms\n", (unsigned)(osal_time_ms() - start));
    }
    print_status();

    printf("after Wi-Fi connect:\n");
    diag_print();

    for (;;) {
        osal_sleep_ms(10000);
        print_status();
    }
}
