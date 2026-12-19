/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * storage - files and small settings that survive reboot and power loss.
 *
 * Backed by a LittleFS filesystem in the "app_data" flash partition,
 * mounted at STORAGE_ROOT. Current implementation: storage_littlefs.c.
 *
 * Paths given to these functions are relative to the storage root and use
 * '/' as separator, e.g. "certs/root_ca.pem". Missing folders are created.
 * Standard C file functions also work on the full path:
 *     fopen(STORAGE_ROOT "/certs/root_ca.pem", "rb")
 *
 * A write replaces the file only once it has completed: if power is lost
 * part-way, the previous content is still there after reboot.
 *
 * Files are stored unencrypted. Anyone with the board can read them out.
 *
 * Call storage_mount() once before anything else. The functions are safe to
 * call from several tasks.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define STORAGE_ROOT          "/data"
#define STORAGE_PATH_MAX      96    /* longest relative path, including the final 0 */
#define STORAGE_KV_KEY_MAX    32    /* longest key, including the final 0 */

/* Suggested locations, so components agree on where things are. */
#define STORAGE_PATH_ROOT_CA      "certs/root_ca.pem"
#define STORAGE_PATH_CLIENT_CERT  "certs/client.pem"
#define STORAGE_PATH_CLIENT_KEY   "certs/client.key"
#define STORAGE_PATH_SERVER_CERT  "certs/server.pem"   /* for servers on this device */
#define STORAGE_PATH_SERVER_KEY   "certs/server.key"
#define STORAGE_KEY_WIFI_SSID     "wifi.ssid"
#define STORAGE_KEY_WIFI_PASS     "wifi.pass"

/* ---- Filesystem ------------------------------------------------------- */

/* Mount the filesystem. The first boot (or a damaged filesystem) formats
 * it first. Returns true if it is mounted afterwards. */
bool storage_mount(void);
void storage_unmount(void);

/* Erase everything. The filesystem stays mounted and empty. */
bool storage_format(void);

/* Capacity and bytes in use. Either pointer may be NULL. */
bool storage_info(size_t *total_bytes, size_t *used_bytes);

/* ---- Files ------------------------------------------------------------ */

bool storage_exists(const char *path);

/* Size in bytes, or -1 if the file does not exist. */
long storage_size(const char *path);

/* Read up to cap bytes from the start of the file.
 * Returns the number of bytes read, or -1 if the file cannot be opened. */
long storage_read(const char *path, void *buf, size_t cap);

/* Read a text file into buf and add the final 0. Returns false if the file
 * is missing or does not fit in cap bytes (including the final 0). */
bool storage_read_text(const char *path, char *buf, size_t cap);

/* Replace the whole file with len bytes. */
bool storage_write(const char *path, const void *data, size_t len);

/* Add len bytes to the end of the file, creating it if needed. */
bool storage_append(const char *path, const void *data, size_t len);

/* Delete a file or an empty folder. Returns true if it is gone afterwards. */
bool storage_remove(const char *path);

/* Call fn for every entry in a folder ("" is the root).
 * Returns the number of entries, or -1 if the folder does not exist. */
typedef void (*storage_list_fn)(const char *name, bool is_dir, size_t size, void *arg);
int storage_list(const char *dir, storage_list_fn fn, void *arg);

/* ---- Settings (key = text value) -------------------------------------- */

/* Keys: 1 to 31 characters from a-z A-Z 0-9 . _ -
 * Each setting is one small file in the "kv" folder. */
bool storage_kv_set(const char *key, const char *value);
/* Returns false if the key is not set or the value does not fit. */
bool storage_kv_get(const char *key, char *value, size_t cap);
bool storage_kv_remove(const char *key);

/* Number helpers on top of the text settings. */
bool    storage_kv_set_int(const char *key, int32_t value);
int32_t storage_kv_get_int(const char *key, int32_t fallback);

#ifdef __cplusplus
}
#endif
