/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* On-device tests for components/storage. They use the folder "t/" and the
 * settings "t.*" only, and leave other stored data alone. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "storage.h"
#include "unity.h"

TEST_CASE("storage mounts and reports its size", "[storage]")
{
    size_t total = 0, used = 0;
    TEST_ASSERT_TRUE(storage_mount());
    TEST_ASSERT_TRUE(storage_mount());          /* second call is harmless */
    TEST_ASSERT_TRUE(storage_info(&total, &used));
    TEST_ASSERT_GREATER_THAN_UINT32(1024 * 1024, total);   /* app_data is about 1.9 MB */
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(total, used);
}

TEST_CASE("data written in the previous run is still there", "[storage]")
{
    /* Proves persistence across a reset. The very first run only writes. */
    char text[16];
    int32_t runs = storage_kv_get_int("t.runs", 0);
    if (runs > 0) {
        TEST_ASSERT_TRUE(storage_read_text("t/persist.txt", text, sizeof(text)));
        TEST_ASSERT_EQUAL_INT((int)runs, atoi(text));
        printf("verified data from run %ld\n", (long)runs);
    } else {
        printf("first run: nothing to verify yet, run the tests once more\n");
    }
    runs++;
    snprintf(text, sizeof(text), "%ld", (long)runs);
    TEST_ASSERT_TRUE(storage_write("t/persist.txt", text, strlen(text)));
    TEST_ASSERT_TRUE(storage_kv_set_int("t.runs", runs));
}

TEST_CASE("file write and read back", "[storage]")
{
    const char data[] = "hello flash";
    char buf[32] = { 0 };

    TEST_ASSERT_TRUE(storage_write("t/a.txt", data, sizeof(data)));
    TEST_ASSERT_TRUE(storage_exists("t/a.txt"));
    TEST_ASSERT_EQUAL_INT(sizeof(data), storage_size("t/a.txt"));
    TEST_ASSERT_EQUAL_INT(sizeof(data), storage_read("t/a.txt", buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING(data, buf);

    /* A read with a small buffer returns only what fits. */
    TEST_ASSERT_EQUAL_INT(5, storage_read("t/a.txt", buf, 5));
}

TEST_CASE("write replaces the whole file", "[storage]")
{
    char buf[32];
    TEST_ASSERT_TRUE(storage_write("t/b.txt", "a long first version", 20));
    TEST_ASSERT_TRUE(storage_write("t/b.txt", "short", 5));
    TEST_ASSERT_EQUAL_INT(5, storage_size("t/b.txt"));
    TEST_ASSERT_TRUE(storage_read_text("t/b.txt", buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("short", buf);

    TEST_ASSERT_TRUE(storage_write("t/b.txt", NULL, 0));    /* empty file */
    TEST_ASSERT_EQUAL_INT(0, storage_size("t/b.txt"));
}

TEST_CASE("append adds to the end", "[storage]")
{
    char buf[16];
    storage_remove("t/c.txt");
    TEST_ASSERT_TRUE(storage_append("t/c.txt", "one,", 4));
    TEST_ASSERT_TRUE(storage_append("t/c.txt", "two", 3));
    TEST_ASSERT_TRUE(storage_read_text("t/c.txt", buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("one,two", buf);
}

TEST_CASE("missing files are reported", "[storage]")
{
    char buf[8];
    TEST_ASSERT_FALSE(storage_exists("t/none.txt"));
    TEST_ASSERT_EQUAL_INT(-1, storage_size("t/none.txt"));
    TEST_ASSERT_EQUAL_INT(-1, storage_read("t/none.txt", buf, sizeof(buf)));
    TEST_ASSERT_FALSE(storage_read_text("t/none.txt", buf, sizeof(buf)));
    TEST_ASSERT_TRUE(storage_remove("t/none.txt"));     /* already gone counts as removed */
}

TEST_CASE("read_text refuses a buffer that is too small", "[storage]")
{
    char buf[4];
    TEST_ASSERT_TRUE(storage_write("t/d.txt", "abcd", 4));
    TEST_ASSERT_FALSE(storage_read_text("t/d.txt", buf, sizeof(buf)));   /* needs 5 */
}

TEST_CASE("bad paths are rejected", "[storage]")
{
    char longpath[STORAGE_PATH_MAX + 8];
    memset(longpath, 'x', sizeof(longpath) - 1);
    longpath[sizeof(longpath) - 1] = '\0';

    TEST_ASSERT_FALSE(storage_write("/abs.txt", "x", 1));
    TEST_ASSERT_FALSE(storage_write("t/../escape.txt", "x", 1));
    TEST_ASSERT_FALSE(storage_write(longpath, "x", 1));
    TEST_ASSERT_FALSE(storage_write("", "x", 1));
    TEST_ASSERT_FALSE(storage_write(NULL, "x", 1));
}

static void count_entry(const char *name, bool is_dir, size_t size, void *arg)
{
    int *files_with_3_bytes = arg;
    if (!is_dir && size == 3 && strncmp(name, "f", 1) == 0) {
        (*files_with_3_bytes)++;
    }
}

TEST_CASE("nested folders, list and remove", "[storage]")
{
    int matched = 0;
    TEST_ASSERT_TRUE(storage_write("t/deep/er/f1", "111", 3));
    TEST_ASSERT_TRUE(storage_write("t/deep/er/f2", "222", 3));
    TEST_ASSERT_EQUAL_INT(2, storage_list("t/deep/er", count_entry, &matched));
    TEST_ASSERT_EQUAL_INT(2, matched);
    TEST_ASSERT_EQUAL_INT(1, storage_list("t/deep", NULL, NULL));
    TEST_ASSERT_EQUAL_INT(-1, storage_list("t/nowhere", NULL, NULL));

    TEST_ASSERT_FALSE(storage_remove("t/deep/er"));      /* folder not empty */
    TEST_ASSERT_TRUE(storage_remove("t/deep/er/f1"));
    TEST_ASSERT_TRUE(storage_remove("t/deep/er/f2"));
    TEST_ASSERT_TRUE(storage_remove("t/deep/er"));
    TEST_ASSERT_TRUE(storage_remove("t/deep"));
    TEST_ASSERT_FALSE(storage_exists("t/deep"));
}

TEST_CASE("a 64 KB file keeps every byte", "[storage]")
{
    enum { CHUNK = 1024, CHUNKS = 64 };
    uint8_t *buf = malloc(CHUNK);
    TEST_ASSERT_NOT_NULL(buf);

    storage_remove("t/big.bin");
    for (int c = 0; c < CHUNKS; c++) {
        for (int i = 0; i < CHUNK; i++) {
            buf[i] = (uint8_t)(c * 7 + i);
        }
        TEST_ASSERT_TRUE(storage_append("t/big.bin", buf, CHUNK));
    }
    TEST_ASSERT_EQUAL_INT(CHUNK * CHUNKS, storage_size("t/big.bin"));

    FILE *f = fopen(STORAGE_ROOT "/t/big.bin", "rb");    /* plain C file access works too */
    TEST_ASSERT_NOT_NULL(f);
    for (int c = 0; c < CHUNKS; c++) {
        TEST_ASSERT_EQUAL_INT(CHUNK, fread(buf, 1, CHUNK, f));
        for (int i = 0; i < CHUNK; i++) {
            if (buf[i] != (uint8_t)(c * 7 + i)) {
                fclose(f);
                free(buf);
                TEST_FAIL_MESSAGE("content differs");
            }
        }
    }
    fclose(f);
    free(buf);
    TEST_ASSERT_TRUE(storage_remove("t/big.bin"));
}

TEST_CASE("settings: set, get, replace, remove", "[storage]")
{
    char value[32];
    TEST_ASSERT_TRUE(storage_kv_set("t.name", "first"));
    TEST_ASSERT_TRUE(storage_kv_get("t.name", value, sizeof(value)));
    TEST_ASSERT_EQUAL_STRING("first", value);

    TEST_ASSERT_TRUE(storage_kv_set("t.name", "second value"));
    TEST_ASSERT_TRUE(storage_kv_get("t.name", value, sizeof(value)));
    TEST_ASSERT_EQUAL_STRING("second value", value);

    TEST_ASSERT_FALSE(storage_kv_get("t.name", value, 4));     /* does not fit */

    TEST_ASSERT_TRUE(storage_kv_remove("t.name"));
    TEST_ASSERT_FALSE(storage_kv_get("t.name", value, sizeof(value)));
}

TEST_CASE("settings: numbers and fallback", "[storage]")
{
    TEST_ASSERT_TRUE(storage_kv_set_int("t.num", -123456));
    TEST_ASSERT_EQUAL_INT32(-123456, storage_kv_get_int("t.num", 7));

    storage_kv_remove("t.num");
    TEST_ASSERT_EQUAL_INT32(7, storage_kv_get_int("t.num", 7));

    TEST_ASSERT_TRUE(storage_kv_set("t.num", "not a number"));
    TEST_ASSERT_EQUAL_INT32(7, storage_kv_get_int("t.num", 7));
    storage_kv_remove("t.num");
}

TEST_CASE("settings: bad keys are rejected", "[storage]")
{
    char value[8];
    TEST_ASSERT_FALSE(storage_kv_set("", "x"));
    TEST_ASSERT_FALSE(storage_kv_set("has/slash", "x"));
    TEST_ASSERT_FALSE(storage_kv_set("has space", "x"));
    TEST_ASSERT_FALSE(storage_kv_set("..", "x"));
    TEST_ASSERT_FALSE(storage_kv_set("a-key-that-is-far-too-long-to-be-accepted", "x"));
    TEST_ASSERT_FALSE(storage_kv_set("t.ok", NULL));
    TEST_ASSERT_FALSE(storage_kv_get(NULL, value, sizeof(value)));
}

TEST_CASE("Wi-Fi credentials and a certificate fit their places", "[storage]")
{
    /* Sizes as net_wifi and net_tls use them: SSID up to 32, password up to 63,
     * a PEM root certificate around 2 KB. */
    char pass[64], back[64];
    memset(pass, 'p', 63);
    pass[63] = '\0';
    TEST_ASSERT_TRUE(storage_kv_set("t.wifi.pass", pass));
    TEST_ASSERT_TRUE(storage_kv_get("t.wifi.pass", back, sizeof(back)));
    TEST_ASSERT_EQUAL_STRING(pass, back);
    storage_kv_remove("t.wifi.pass");

    char *pem = malloc(2048);
    TEST_ASSERT_NOT_NULL(pem);
    memset(pem, 'C', 2048);
    TEST_ASSERT_TRUE(storage_write("t/certs/root_ca.pem", pem, 2048));
    TEST_ASSERT_EQUAL_INT(2048, storage_size("t/certs/root_ca.pem"));
    free(pem);
    storage_remove("t/certs/root_ca.pem");
    storage_remove("t/certs");
}
