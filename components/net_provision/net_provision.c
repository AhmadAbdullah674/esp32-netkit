/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

#include "net_provision.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "driver/uart.h"
#include "esp_rom_crc.h"
#include "net_wifi.h"
#include "storage.h"
#include "sdkconfig.h"

#define CONSOLE_UART  ((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM)

/* A terminal ends a line with CR, LF or CR LF. After a CR, one LF is skipped. */
static bool s_last_was_cr;

/* One byte from the console, or -1 after timeout_ms. */
static int read_byte(uint32_t timeout_ms)
{
    uint8_t byte;
    int n = uart_read_bytes(CONSOLE_UART, &byte, 1, pdMS_TO_TICKS(timeout_ms));
    return n == 1 ? byte : -1;
}

enum { ECHO_TEXT, ECHO_STARS, ECHO_NONE };

/* Read one line into buf (waits for ever). Echoes the characters, stars, or nothing. */
static void read_line(char *buf, size_t cap, int echo)
{
    size_t len = 0;
    for (;;) {
        int c = read_byte(1000);
        if (c < 0) {
            continue;
        }
        if (c == '\n' && s_last_was_cr) {
            s_last_was_cr = false;
            continue;
        }
        s_last_was_cr = (c == '\r');
        if (c == '\r' || c == '\n') {
            break;
        }
        if (c == 0x08 || c == 0x7f) {           /* backspace, delete */
            if (len > 0) {
                len--;
                if (echo != ECHO_NONE) {
                    printf("\b \b");
                    fflush(stdout);
                }
            }
            continue;
        }
        if (c >= 0x20 && c < 0x7f && len + 1 < cap) {
            buf[len++] = (char)c;
            if (echo != ECHO_NONE) {
                putchar(echo == ECHO_STARS ? '*' : c);
                fflush(stdout);
            }
        }
    }
    buf[len] = '\0';
    printf("\n");
}

/* True if Enter arrives within window_ms. */
static bool enter_pressed(uint32_t window_ms)
{
    TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(window_ms);
    while ((int32_t)(end - xTaskGetTickCount()) > 0) {
        int c = read_byte(50);
        if (c == '\r' || c == '\n') {
            s_last_was_cr = (c == '\r');
            return true;
        }
    }
    return false;
}

static void ask_and_store(void)
{
    char ssid[NET_WIFI_SSID_MAX + 2];
    char pass[NET_WIFI_PASS_MAX + 2];

    for (;;) {
        printf("Wi-Fi name: ");
        fflush(stdout);
        read_line(ssid, sizeof(ssid), ECHO_TEXT);

        printf("Password: ");
        fflush(stdout);
        read_line(pass, sizeof(pass), ECHO_STARS);

        bool saved = net_wifi_set_credentials(ssid, pass);
        memset(pass, 0, sizeof(pass));
        if (saved) {
            printf("Wi-Fi settings saved.\n");
            return;
        }
        printf("Wi-Fi settings not saved: the name must be 1 to %d characters and the password %d to %d. Try again.\n",
               NET_WIFI_SSID_MAX, NET_WIFI_PASS_MIN, NET_WIFI_PASS_MAX);
    }
}

/* Split "word rest of line" in place. Returns the rest ("" if none). */
static char *split_word(char *line)
{
    char *space = strchr(line, ' ');
    if (space == NULL) {
        return line + strlen(line);
    }
    *space = '\0';
    while (space[1] == ' ') {
        space++;
    }
    return space + 1;
}

/* ---- File transfer ("put") --------------------------------------------- */

static struct {
    char name[STORAGE_PATH_MAX];
    uint8_t *data;              /* NULL: no transfer is running */
    size_t size, got;
    uint32_t crc;
} s_put;

const char *net_provision_put_begin(const char *name, size_t size, uint32_t crc)
{
    free(s_put.data);           /* a transfer that was never finished */
    s_put.data = NULL;
    if (name == NULL || name[0] == '\0' || strlen(name) >= sizeof(s_put.name)) {
        return "the file name is missing or too long";
    }
    _Static_assert(NET_PROVISION_PUT_MAX == 16384, "the message below names the limit");
    if (size == 0 || size > NET_PROVISION_PUT_MAX) {
        return "the size must be 1 to 16384 bytes";
    }
    s_put.data = malloc(size);
    if (s_put.data == NULL) {
        return "out of memory";
    }
    strcpy(s_put.name, name);
    s_put.size = size;
    s_put.got = 0;
    s_put.crc = crc;
    return NULL;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    c |= 0x20;                  /* lower case */
    return (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
}

const char *net_provision_put_line(const char *hex, size_t *left)
{
    const char *why = NULL;
    if (s_put.data == NULL) {
        return "no file transfer is running";
    }
    if (hex == NULL || hex[0] == '\0') {
        why = "cancelled";
    }
    for (; why == NULL && hex[0] != '\0'; hex += 2) {
        int high = hex_digit(hex[0]);
        int low = (high < 0) ? -1 : hex_digit(hex[1]);
        if (low < 0) {
            why = "a data line must be hex digits, two for each byte";
        } else if (s_put.got == s_put.size) {
            why = "more data arrived than the size given";
        } else {
            s_put.data[s_put.got++] = (uint8_t)(high << 4 | low);
        }
    }
    bool complete = why == NULL && s_put.got == s_put.size;
    if (complete && esp_rom_crc32_le(0, s_put.data, s_put.size) != s_put.crc) {
        why = "the data arrived damaged (its CRC does not match)";
    } else if (complete && !storage_write(s_put.name, s_put.data, s_put.size)) {
        why = "the file could not be written (a bad name, or storage is full)";
    }
    if (left != NULL) {
        *left = (why == NULL) ? s_put.size - s_put.got : 0;
    }
    if (why != NULL || complete) {
        free(s_put.data);
        s_put.data = NULL;
    }
    return why;
}

/* "put NAME SIZE CRC": then one "data> " prompt for each line of hex, not echoed
 * (the file may be a private key). */
static void put_file(char *name)
{
    char line[160];
    char *size_text = split_word(name);
    char *crc_text = split_word(size_text);
    size_t size = strtoul(size_text, NULL, 10);
    size_t left = size;
    const char *why = (crc_text[0] == '\0') ? "use: put NAME SIZE CRC (tools/board_setup.py --put does it)"
                      : net_provision_put_begin(name, size, (uint32_t)strtoul(crc_text, NULL, 16));
    while (why == NULL && left > 0) {
        printf("data> ");
        fflush(stdout);
        read_line(line, sizeof(line), ECHO_NONE);
        why = net_provision_put_line(line, &left);
    }
    if (why == NULL) {
        printf("saved %s (%u bytes)\n", name, (unsigned)size);
    } else {
        printf("not saved: %s\n", why);
    }
}

/* Small command prompt, used by a person or by tools/board_setup.py. */
static void setup_console(void)
{
    char line[160];
    printf("Setup. Commands: wifi | set KEY VALUE | mac MODE | put (a file, from the computer) | help | "
           "(empty line to continue)\n");
    for (;;) {
        printf("setup> ");
        fflush(stdout);
        read_line(line, sizeof(line), ECHO_TEXT);

        char *arg = split_word(line);
        if (line[0] == '\0' || strcmp(line, "done") == 0) {
            return;
        }
        if (strcmp(line, "wifi") == 0) {
            ask_and_store();
        } else if (strcmp(line, "set") == 0) {
            char *value = split_word(arg);
            if (storage_kv_set(arg, value)) {
                printf("saved %s\n", arg);
            } else {
                printf("not saved: the key may use a-z A-Z 0-9 . _ - (up to 31 characters)\n");
            }
        } else if (strcmp(line, "mac") == 0) {
            if (net_wifi_set_mac_mode(arg)) {
                printf("saved mac mode %s\n", arg);
            } else {
                printf("not saved: use private, random, factory or aa:bb:cc:dd:ee:ff\n");
            }
        } else if (strcmp(line, "put") == 0) {
            put_file(arg);
        } else {
            printf("wifi            enter the Wi-Fi name and password\n"
                   "set KEY VALUE   store a setting (VALUE may contain spaces)\n"
                   "mac MODE        private | random | factory | aa:bb:cc:dd:ee:ff\n"
                   "put NAME SIZE CRC   store a file sent as lines of hex; from the computer:\n"
                   "                ./run.sh <app> put-file LOCAL NAME\n"
                   "(empty line)    leave setup and continue\n");
        }
    }
}

bool net_provision_serial(uint32_t window_ms)
{
    bool have = net_wifi_has_credentials();
    if (have && window_ms == 0) {
        return true;
    }

    /* The UART driver is needed only to read input; it is removed afterwards. */
    bool installed_here = false;
    if (!uart_is_driver_installed(CONSOLE_UART)) {
        if (uart_driver_install(CONSOLE_UART, 256, 0, 0, NULL, 0) != ESP_OK) {
            return have;
        }
        installed_here = true;
    }
    uart_flush_input(CONSOLE_UART);

    if (!have) {
        printf("\nNo Wi-Fi settings stored yet.\n");
        ask_and_store();
    }
    if (window_ms > 0) {
        printf("\nPress Enter within %u s for setup (Wi-Fi and other settings)...\n",
               (unsigned)(window_ms / 1000));
        if (enter_pressed(window_ms)) {
            setup_console();
        }
    }

    if (installed_here) {
        uart_driver_delete(CONSOLE_UART);
    }
    return net_wifi_has_credentials();
}
