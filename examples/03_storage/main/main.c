/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * 03_storage - settings and files that survive a reset.
 *
 * Each boot: count the boot in a setting, add a line to a log file,
 * then show what is stored and how full the filesystem is.
 * Press the EN button a few times and watch the numbers grow.
 */
#include <stdio.h>
#include <string.h>

#include "diag.h"
#include "storage.h"

static void print_entry(const char *name, bool is_dir, size_t size, void *arg)
{
    (void)arg;
    if (is_dir) {
        printf("  %s/\n", name);
    } else {
        printf("  %-20s %u bytes\n", name, (unsigned)size);
    }
}

void app_main(void)
{
    if (!storage_mount()) {
        printf("storage: mount failed (is the app_data partition in the partition table?)\n");
        return;
    }

    /* A setting: one number, kept across resets. */
    int32_t boots = storage_kv_get_int("boot_count", 0) + 1;
    storage_kv_set_int("boot_count", boots);
    printf("boot number %ld\n", (long)boots);

    /* A file: one more line per boot. */
    char line[48];
    int len = snprintf(line, sizeof(line), "boot %ld\n", (long)boots);
    storage_append("logs/boots.txt", line, (size_t)len);

    /* Read the last part of it back. */
    char text[256];
    if (storage_read_text("logs/boots.txt", text, sizeof(text))) {
        printf("logs/boots.txt:\n%s", text);
    } else {
        printf("logs/boots.txt is now %ld bytes, too long to print here; starting it again\n",
               storage_size("logs/boots.txt"));
        storage_remove("logs/boots.txt");
    }

    printf("folders in %s:\n", STORAGE_ROOT);
    storage_list("", print_entry, NULL);
    printf("settings (kv/):\n");
    storage_list("kv", print_entry, NULL);

    size_t total, used;
    if (storage_info(&total, &used)) {
        printf("filesystem: %u of %u KB used\n", (unsigned)(used / 1024), (unsigned)(total / 1024));
    }
    diag_print();
}
