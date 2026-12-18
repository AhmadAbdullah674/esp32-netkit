#include "net_provision.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "driver/uart.h"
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

/* Read one line into buf (waits for ever). Echoes the characters, or stars. */
static void read_line(char *buf, size_t cap, bool mask)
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
                printf("\b \b");
                fflush(stdout);
            }
            continue;
        }
        if (c >= 0x20 && c < 0x7f && len + 1 < cap) {
            buf[len++] = (char)c;
            putchar(mask ? '*' : c);
            fflush(stdout);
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
        read_line(ssid, sizeof(ssid), false);

        printf("Password: ");
        fflush(stdout);
        read_line(pass, sizeof(pass), true);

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

/* Small command prompt, used by a person or by tools/board_setup.py. */
static void setup_console(void)
{
    char line[160];
    printf("Setup. Commands: wifi | set KEY VALUE | mac MODE | help | (empty line to continue)\n");
    for (;;) {
        printf("setup> ");
        fflush(stdout);
        read_line(line, sizeof(line), false);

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
        } else {
            printf("wifi            enter the Wi-Fi name and password\n"
                   "set KEY VALUE   store a setting (VALUE may contain spaces)\n"
                   "mac MODE        private | random | factory | aa:bb:cc:dd:ee:ff\n"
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
