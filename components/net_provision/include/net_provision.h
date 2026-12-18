/*
 * net_provision - enter Wi-Fi credentials and other settings on the serial console.
 *
 * Works with a person typing in a monitor, or with tools/board_setup.py
 * (./run.sh <app> wifi-set, ./run.sh <app> set KEY VALUE), which answers
 * the same prompts. The Wi-Fi password is shown as stars.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Call once at boot, after storage_mount() and before net_wifi_start().
 *
 *  - No Wi-Fi credentials stored: asks for them and waits until entered.
 *  - Then, for window_ms, offers a setup prompt ("press Enter"). Commands:
 *        wifi             enter the Wi-Fi name and password again
 *        set KEY VALUE    store a setting (storage_kv_set)
 *        mac MODE         private | random | factory | aa:bb:cc:dd:ee:ff
 *        (empty line)     continue booting
 *    Pass 0 to skip the offer.
 *
 * Returns true if valid Wi-Fi credentials are stored when it returns.
 */
bool net_provision_serial(uint32_t window_ms);

#ifdef __cplusplus
}
#endif
