/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* On-device tests for components/arducam.
 *
 * They pass with and without a camera attached: they cover setting up and
 * releasing the two buses, not the camera's answers. Whether a camera is
 * wired correctly is what examples/14_camera_probe checks. */

#include <string.h>

#include "arducam.h"
#include "diag.h"
#include "unity.h"

/* The wiring of examples/14_camera_probe. */
static const arducam_config_t CAM_PINS = {
    .pin_cs = 5, .pin_mosi = 23, .pin_miso = 19, .pin_sck = 18,
    .pin_sda = 21, .pin_scl = 22,
};

TEST_CASE("arducam: open without a configuration fails with a reason", "[arducam]")
{
    TEST_ASSERT_NULL(arducam_open(NULL));
    TEST_ASSERT_TRUE(strlen(arducam_last_error()) > 0);
}

TEST_CASE("arducam: a pin that does not exist is refused", "[arducam]")
{
    arducam_config_t cfg = CAM_PINS;
    cfg.pin_sda = 99;
    TEST_ASSERT_NULL(arducam_open(&cfg));
    TEST_ASSERT_NOT_NULL(strstr(arducam_last_error(), "I2C"));

    /* Nothing was left behind: the right pins work afterwards. */
    arducam_t *cam = arducam_open(&CAM_PINS);
    TEST_ASSERT_NOT_NULL_MESSAGE(cam, arducam_last_error());
    arducam_close(cam);
}

TEST_CASE("arducam: a second camera is refused while one is open", "[arducam]")
{
    arducam_t *cam = arducam_open(&CAM_PINS);
    TEST_ASSERT_NOT_NULL_MESSAGE(cam, arducam_last_error());
    TEST_ASSERT_NULL(arducam_open(&CAM_PINS));
    arducam_close(cam);
}

TEST_CASE("arducam: a refused SPI setting keeps the one before", "[arducam]")
{
    arducam_t *cam = arducam_open(&CAM_PINS);
    TEST_ASSERT_NOT_NULL_MESSAGE(cam, arducam_last_error());

    TEST_ASSERT_TRUE(arducam_spi_set(cam, 1000000, 0));
    TEST_ASSERT_EQUAL_UINT32(1000000, arducam_spi_hz(cam));
    TEST_ASSERT_FALSE(arducam_spi_set(cam, 1000000, 4));
    TEST_ASSERT_FALSE(arducam_spi_set(cam, 0, 0));
    TEST_ASSERT_EQUAL_UINT32(1000000, arducam_spi_hz(cam));

    /* SPI has no acknowledge, so a transfer works with nothing attached. */
    uint8_t value;
    TEST_ASSERT_TRUE(arducam_chip_read(cam, ARDUCAM_REG_TEST, &value));
    arducam_close(cam);
}

TEST_CASE("arducam: open and close give the memory back", "[arducam]")
{
    arducam_t *cam = arducam_open(&CAM_PINS);       /* first use may allocate once for good */
    TEST_ASSERT_NOT_NULL_MESSAGE(cam, arducam_last_error());
    arducam_close(cam);

    diag_heap_t before, after;
    diag_get_heap(&before);
    for (int i = 0; i < 5; i++) {
        uint8_t buf[64];
        cam = arducam_open(&CAM_PINS);
        TEST_ASSERT_NOT_NULL_MESSAGE(cam, arducam_last_error());
        TEST_ASSERT_TRUE(arducam_fifo_read(cam, buf, sizeof(buf)));
        arducam_close(cam);
    }
    diag_get_heap(&after);
    TEST_ASSERT_UINT32_WITHIN(64, before.free, after.free);
}
