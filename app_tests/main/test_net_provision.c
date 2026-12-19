/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * net_provision: the file transfer behind the setup prompt's "put" command,
 * without the serial port. The prompt itself is driven from the computer by
 * tools/board_setup.py (./run.sh <app> put-file LOCAL NAME).
 */
#include <string.h>

#include "net_provision.h"
#include "storage.h"
#include "unity.h"

#define NAME  "test/put.bin"

TEST_CASE("provision: a file sent as lines of hex is checked and stored", "[provision]")
{
    TEST_ASSERT_TRUE(storage_mount());
    storage_remove(NAME);
    size_t left = 99;
    char text[16];

    /* The CRC-32 of "123456789" is cbf43926 (the value zlib gives on the computer). */
    TEST_ASSERT_NULL(net_provision_put_begin(NAME, 9, 0xcbf43926));
    TEST_ASSERT_NULL(net_provision_put_line("3132333435", &left));
    TEST_ASSERT_EQUAL(4, left);
    TEST_ASSERT_FALSE_MESSAGE(storage_exists(NAME), "stored before the file was complete");
    TEST_ASSERT_NULL(net_provision_put_line("36373839", &left));
    TEST_ASSERT_EQUAL(0, left);
    TEST_ASSERT_TRUE(storage_read_text(NAME, text, sizeof(text)));
    TEST_ASSERT_EQUAL_STRING("123456789", text);
    TEST_ASSERT_NOT_NULL_MESSAGE(net_provision_put_line("00", &left), "the transfer should be over");

    /* Every byte value, 64 bytes to a line, digits in both cases. */
    static const char digits[2][17] = { "0123456789abcdef", "0123456789ABCDEF" };
    char line[129];
    uint8_t back[256];
    TEST_ASSERT_NULL(net_provision_put_begin(NAME, 256, 0x29058c73));
    for (int row = 0; row < 4; row++) {
        for (int i = 0; i < 64; i++) {
            int value = row * 64 + i;
            line[2 * i] = digits[row & 1][value >> 4];
            line[2 * i + 1] = digits[row & 1][value & 15];
        }
        line[128] = '\0';
        TEST_ASSERT_NULL(net_provision_put_line(line, &left));
        TEST_ASSERT_EQUAL(192 - row * 64, left);
    }
    TEST_ASSERT_EQUAL(256, storage_read(NAME, back, sizeof(back)));
    for (int i = 0; i < 256; i++) {
        TEST_ASSERT_EQUAL(i, back[i]);
    }
    TEST_ASSERT_TRUE(storage_remove(NAME));
}

TEST_CASE("provision: a damaged or malformed file transfer stores nothing", "[provision]")
{
    TEST_ASSERT_TRUE(storage_mount());
    TEST_ASSERT_TRUE(storage_write(NAME, "old", 3));
    size_t left = 99;

    /* One wrong byte, so the CRC does not match. */
    TEST_ASSERT_NULL(net_provision_put_begin(NAME, 9, 0xcbf43926));
    const char *why = net_provision_put_line("313233343536373830", &left);
    TEST_ASSERT_NOT_NULL(why);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(why, "CRC"), why);
    TEST_ASSERT_EQUAL(0, left);

    /* Each of these ends the transfer: half a byte, not hex, too much, an empty line. */
    static const char *const bad[] = { "313", "31zz", "31323334353637383930", "" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        TEST_ASSERT_NULL(net_provision_put_begin(NAME, 9, 0xcbf43926));
        TEST_ASSERT_NOT_NULL_MESSAGE(net_provision_put_line(bad[i], &left), bad[i]);
        TEST_ASSERT_NOT_NULL_MESSAGE(net_provision_put_line("3132", &left), "the transfer should be over");
    }
    TEST_ASSERT_EQUAL_MESSAGE(3, storage_size(NAME), "a failed transfer changed the file");

    /* Transfers that may not start, and a name storage refuses (the CRC-32 of "A" is d3d99e8b). */
    TEST_ASSERT_NOT_NULL(net_provision_put_begin("", 9, 0));
    TEST_ASSERT_NOT_NULL(net_provision_put_begin(NAME, 0, 0));
    TEST_ASSERT_NOT_NULL(net_provision_put_begin(NAME, NET_PROVISION_PUT_MAX + 1, 0));
    TEST_ASSERT_NULL(net_provision_put_begin("../outside", 1, 0xd3d99e8b));
    TEST_ASSERT_NOT_NULL(net_provision_put_line("41", &left));
    TEST_ASSERT_TRUE(storage_remove(NAME));
}
