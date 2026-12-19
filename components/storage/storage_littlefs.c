/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* storage implementation: LittleFS in the "app_data" partition, through ESP-IDF's VFS. */

#include "storage.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_littlefs.h"

#define PARTITION_LABEL  "app_data"
#define KV_DIR           "kv"
#define FULL_PATH_MAX    (sizeof(STORAGE_ROOT) + 1 + STORAGE_PATH_MAX)

/* Build "/data/<path>". Rejects absolute paths, "..", and over-long paths. */
static bool full_path(const char *path, char *out, size_t cap)
{
    if (path == NULL || path[0] == '/' || strstr(path, "..") != NULL ||
        strlen(path) >= STORAGE_PATH_MAX) {
        return false;
    }
    int n = (path[0] == '\0') ? snprintf(out, cap, "%s", STORAGE_ROOT)
                              : snprintf(out, cap, "%s/%s", STORAGE_ROOT, path);
    return n > 0 && (size_t)n < cap;
}

/* Create every folder leading up to the file named by full. */
static bool make_parent_dirs(char *full)
{
    for (char *p = full + sizeof(STORAGE_ROOT); *p != '\0'; p++) {
        if (*p != '/') {
            continue;
        }
        *p = '\0';
        int rc = mkdir(full, 0775);
        *p = '/';
        if (rc != 0 && errno != EEXIST) {
            return false;
        }
    }
    return true;
}

static bool write_file(const char *path, const char *mode, const void *data, size_t len)
{
    char full[FULL_PATH_MAX];
    if (!full_path(path, full, sizeof(full)) || path[0] == '\0' || (data == NULL && len > 0)) {
        return false;
    }
    if (!make_parent_dirs(full)) {
        return false;
    }
    FILE *f = fopen(full, mode);
    if (f == NULL) {
        return false;
    }
    bool ok = (len == 0) || (fwrite(data, 1, len, f) == len);
    /* LittleFS commits the new content when the file is closed. */
    if (fclose(f) != 0) {
        ok = false;
    }
    return ok;
}

/* ---- Filesystem ------------------------------------------------------- */

bool storage_mount(void)
{
    if (esp_littlefs_mounted(PARTITION_LABEL)) {
        return true;
    }
    const esp_vfs_littlefs_conf_t conf = {
        .base_path = STORAGE_ROOT,
        .partition_label = PARTITION_LABEL,
        .format_if_mount_failed = true,
    };
    return esp_vfs_littlefs_register(&conf) == ESP_OK;
}

void storage_unmount(void)
{
    if (esp_littlefs_mounted(PARTITION_LABEL)) {
        esp_vfs_littlefs_unregister(PARTITION_LABEL);
    }
}

bool storage_format(void)
{
    return esp_littlefs_format(PARTITION_LABEL) == ESP_OK;
}

bool storage_info(size_t *total_bytes, size_t *used_bytes)
{
    size_t total = 0, used = 0;
    if (esp_littlefs_info(PARTITION_LABEL, &total, &used) != ESP_OK) {
        return false;
    }
    if (total_bytes != NULL) {
        *total_bytes = total;
    }
    if (used_bytes != NULL) {
        *used_bytes = used;
    }
    return true;
}

/* ---- Files ------------------------------------------------------------ */

bool storage_exists(const char *path)
{
    char full[FULL_PATH_MAX];
    struct stat st;
    return full_path(path, full, sizeof(full)) && stat(full, &st) == 0;
}

long storage_size(const char *path)
{
    char full[FULL_PATH_MAX];
    struct stat st;
    if (!full_path(path, full, sizeof(full)) || stat(full, &st) != 0 || S_ISDIR(st.st_mode)) {
        return -1;
    }
    return (long)st.st_size;
}

long storage_read(const char *path, void *buf, size_t cap)
{
    char full[FULL_PATH_MAX];
    if (!full_path(path, full, sizeof(full)) || buf == NULL) {
        return -1;
    }
    FILE *f = fopen(full, "rb");
    if (f == NULL) {
        return -1;
    }
    size_t n = fread(buf, 1, cap, f);
    bool failed = ferror(f) != 0;
    fclose(f);
    return failed ? -1 : (long)n;
}

bool storage_read_text(const char *path, char *buf, size_t cap)
{
    long size = storage_size(path);
    if (size < 0 || buf == NULL || (size_t)size >= cap) {
        return false;
    }
    long n = storage_read(path, buf, (size_t)size);
    if (n != size) {
        return false;
    }
    buf[n] = '\0';
    return true;
}

bool storage_write(const char *path, const void *data, size_t len)
{
    return write_file(path, "wb", data, len);
}

bool storage_append(const char *path, const void *data, size_t len)
{
    return write_file(path, "ab", data, len);
}

bool storage_remove(const char *path)
{
    char full[FULL_PATH_MAX];
    struct stat st;
    if (!full_path(path, full, sizeof(full)) || path[0] == '\0') {
        return false;
    }
    if (stat(full, &st) != 0) {
        return true;    /* already gone */
    }
    return (S_ISDIR(st.st_mode) ? rmdir(full) : unlink(full)) == 0;
}

int storage_list(const char *dir, storage_list_fn fn, void *arg)
{
    char full[FULL_PATH_MAX];
    if (!full_path(dir, full, sizeof(full))) {
        return -1;
    }
    DIR *d = opendir(full);
    if (d == NULL) {
        return -1;
    }

    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(d)) != NULL) {
        count++;
        if (fn == NULL) {
            continue;
        }
        char child[FULL_PATH_MAX + 1 + sizeof(entry->d_name)];
        struct stat st = { 0 };
        snprintf(child, sizeof(child), "%s/%s", full, entry->d_name);
        bool is_dir = entry->d_type == DT_DIR;
        size_t size = (!is_dir && stat(child, &st) == 0) ? (size_t)st.st_size : 0;
        fn(entry->d_name, is_dir, size, arg);
    }
    closedir(d);
    return count;
}

/* ---- Settings --------------------------------------------------------- */

static bool kv_path(const char *key, char *out, size_t cap)
{
    if (key == NULL) {
        return false;
    }
    size_t len = strlen(key);
    if (len == 0 || len >= STORAGE_KV_KEY_MAX) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        char c = key[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '.' || c == '_' || c == '-';
        if (!ok) {
            return false;
        }
    }
    /* A key made only of dots would name a folder. */
    if (strspn(key, ".") == len) {
        return false;
    }
    return snprintf(out, cap, KV_DIR "/%s", key) < (int)cap;
}

bool storage_kv_set(const char *key, const char *value)
{
    char path[sizeof(KV_DIR) + 1 + STORAGE_KV_KEY_MAX];
    return value != NULL && kv_path(key, path, sizeof(path)) &&
           storage_write(path, value, strlen(value));
}

bool storage_kv_get(const char *key, char *value, size_t cap)
{
    char path[sizeof(KV_DIR) + 1 + STORAGE_KV_KEY_MAX];
    return kv_path(key, path, sizeof(path)) && storage_read_text(path, value, cap);
}

bool storage_kv_remove(const char *key)
{
    char path[sizeof(KV_DIR) + 1 + STORAGE_KV_KEY_MAX];
    return kv_path(key, path, sizeof(path)) && storage_remove(path);
}

bool storage_kv_set_int(const char *key, int32_t value)
{
    char text[12];
    snprintf(text, sizeof(text), "%ld", (long)value);
    return storage_kv_set(key, text);
}

int32_t storage_kv_get_int(const char *key, int32_t fallback)
{
    char text[12];
    if (!storage_kv_get(key, text, sizeof(text))) {
        return fallback;
    }
    char *end;
    long value = strtol(text, &end, 10);
    return (end == text || *end != '\0') ? fallback : (int32_t)value;
}
