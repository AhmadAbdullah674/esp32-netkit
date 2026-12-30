/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* On-device tests for components/arducam.
 *
 * They pass with and without a camera attached: they cover setting up and
 * releasing the two buses, not the camera's answers. Whether a camera is
 * wired correctly is what examples/14_camera_probe checks. The one test
 * that needs the camera's answers is ignored when none is attached. */

#include <string.h>

#include "arducam.h"
#include "diag.h"
#include "osal.h"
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

TEST_CASE("arducam: limits that are not allowed are refused", "[arducam]")
{
    arducam_t *cam = arducam_open(&CAM_PINS);
    TEST_ASSERT_NOT_NULL_MESSAGE(cam, arducam_last_error());

    /* Before arducam_set_mode() nothing is sent, so this needs no camera. */
    const arducam_tune_t good = { 1, 4, 2, ARDUCAM_AWB_OFFICE, 0 };
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_tune(cam, &good), arducam_last_error());

    static const arducam_tune_t BAD[] = {
        { 3, 8, 1, ARDUCAM_AWB_AUTO, 0 },          /* brightness */
        { -3, 8, 1, ARDUCAM_AWB_AUTO, 0 },
        { 0, 3, 1, ARDUCAM_AWB_AUTO, 0 },          /* gain: not a power of two */
        { 0, 1, 1, ARDUCAM_AWB_AUTO, 0 },
        { 0, 8, 0, ARDUCAM_AWB_AUTO, 0 },          /* slow */
        { 0, 8, 3, ARDUCAM_AWB_AUTO, 0 },
        { 0, 8, 8, ARDUCAM_AWB_AUTO, 0 },
        { 0, 8, 1, ARDUCAM_AWB_SENSOR + 1, 0 }, /* white balance */
        { 0, 8, 1, ARDUCAM_AWB_AUTO, 5 },       /* warm */
    };
    for (int i = 0; i < (int)(sizeof(BAD) / sizeof(BAD[0])); i++) {
        TEST_ASSERT_FALSE(arducam_set_tune(cam, &BAD[i]));
        TEST_ASSERT_NOT_NULL(strstr(arducam_last_error(), "tune"));
    }
    arducam_close(cam);
}

TEST_CASE("arducam: the limits reach the sensor", "[arducam]")
{
    arducam_config_t cfg = CAM_PINS;
    cfg.spi_hz = ARDUCAM_SPI_MAX_HZ;
    cfg.i2c_hz = 400000;
    arducam_t *cam = arducam_open(&cfg);
    TEST_ASSERT_NOT_NULL_MESSAGE(cam, arducam_last_error());
    arducam_id_t id;
    if (!arducam_reset(cam) || !arducam_sensor_id(cam, &id)) {
        arducam_close(cam);
        TEST_IGNORE_MESSAGE("no camera attached");
    }

    /* Half the clock and a gain of at most 2, given before the set-up. */
    arducam_tune_t tune = { 0, 2, 2, ARDUCAM_AWB_AUTO, 0 };
    arducam_status_t st;
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_tune(cam, &tune), arducam_last_error());
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_mode(cam, ARDUCAM_FORMAT_YUYV, 160, 120), arducam_last_error());
    osal_sleep_ms(2000);
    TEST_ASSERT_TRUE_MESSAGE(arducam_get_status(cam, &st), arducam_last_error());
    TEST_ASSERT_EQUAL(2, st.clock_div);
    TEST_ASSERT_TRUE(st.gain_x16 >= 16 && st.gain_x16 <= 32);
    TEST_ASSERT_TRUE(st.exposure > 0);
    /* 31 pictures a second were measured at half the clock, 63 at the full one. */
    TEST_ASSERT_INT_WITHIN(8, 31, arducam_vsync_count(cam, 1000));

    /* A change while the sensor runs: a quarter of the clock, 16 a second. */
    tune.slow = 4;
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_tune(cam, &tune), arducam_last_error());
    TEST_ASSERT_TRUE(arducam_get_status(cam, &st));
    TEST_ASSERT_EQUAL(4, st.clock_div);
    TEST_ASSERT_INT_WITHIN(5, 16, arducam_vsync_count(cam, 1000));
    uint32_t bytes = 0;
    TEST_ASSERT_TRUE_MESSAGE(arducam_capture(cam, 1000, &bytes), arducam_last_error());
    TEST_ASSERT_EQUAL_UINT32(160 * 120 * 2, bytes);

    /* The clock is never divided by more than 4: 640 x 480 needs 4 by itself. */
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_mode(cam, ARDUCAM_FORMAT_YUYV, 640, 480), arducam_last_error());
    TEST_ASSERT_TRUE(arducam_get_status(cam, &st));
    TEST_ASSERT_EQUAL(4, st.clock_div);
    arducam_close(cam);
}
