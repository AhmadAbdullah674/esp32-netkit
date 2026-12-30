/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* On-device tests for components/arducam.
 *
 * They pass with and without a camera attached: they cover setting up and
 * releasing the two buses, not the camera's answers. Whether a camera is
 * wired correctly is what examples/14_camera_probe checks. The one test
 * that needs the camera's answers is ignored when none is attached. */

#include <stdlib.h>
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
    const arducam_tune_t good = { .ae_level = 1, .gain_max = 4, .slow = 2, .awb = ARDUCAM_AWB_OFFICE };
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_tune(cam, &good), arducam_last_error());
    const arducam_tune_t all = { .gain_max = 8, .slow = 2, .awb = ARDUCAM_AWB_HOLD, .mains = 50,
                                 .ae = ARDUCAM_AE_FLICKERS, .denoise = 1, .line_hz = 20160 };
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_tune(cam, &all), arducam_last_error());
    /* Nothing to measure before pictures are set up. */
    TEST_ASSERT_EQUAL(-1, arducam_measure_line_rate(cam, 1000));

    static const arducam_tune_t BAD[] = {
        { .ae_level = 3, .gain_max = 8, .slow = 1, .awb = ARDUCAM_AWB_AUTO },    /* brightness */
        { .ae_level = -3, .gain_max = 8, .slow = 1, .awb = ARDUCAM_AWB_AUTO },
        { .gain_max = 3, .slow = 1, .awb = ARDUCAM_AWB_AUTO },    /* gain: not a power of two */
        { .gain_max = 1, .slow = 1, .awb = ARDUCAM_AWB_AUTO },
        { .gain_max = 8, .slow = 0, .awb = ARDUCAM_AWB_AUTO },    /* slow */
        { .gain_max = 8, .slow = 3, .awb = ARDUCAM_AWB_AUTO },
        { .gain_max = 8, .slow = 8, .awb = ARDUCAM_AWB_AUTO },
        { .gain_max = 8, .slow = 1, .awb = ARDUCAM_AWB_HOLD + 1 },    /* white balance */
        { .gain_max = 8, .slow = 1, .awb = ARDUCAM_AWB_AUTO, .warm = 5 },    /* warm */
        { .gain_max = 8, .slow = 1, .awb = ARDUCAM_AWB_AUTO, .mains = 55 },    /* mains: only 0, 50 and 60 */
        { .gain_max = 8, .slow = 1, .awb = ARDUCAM_AWB_AUTO, .ae = ARDUCAM_AE_FLICKERS },    /* needs mains */
        { .gain_max = 8, .slow = 1, .awb = ARDUCAM_AWB_AUTO, .mains = 60, .ae = ARDUCAM_AE_FLICKERS + 1 },
        { .gain_max = 8, .slow = 1, .awb = ARDUCAM_AWB_AUTO, .denoise = 2 },    /* denoise */
        { .gain_max = 8, .slow = 1, .awb = ARDUCAM_AWB_AUTO, .mains = 60, .line_hz = 5000 },    /* line rate */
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
    arducam_tune_t tune = { .gain_max = 2, .slow = 2, .awb = ARDUCAM_AWB_AUTO };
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

/* Open the camera for a test that needs its answers; NULL if none is attached. */
static arducam_t *open_attached(void)
{
    arducam_config_t cfg = CAM_PINS;
    cfg.spi_hz = ARDUCAM_SPI_MAX_HZ;
    cfg.i2c_hz = 400000;
    arducam_t *cam = arducam_open(&cfg);
    TEST_ASSERT_NOT_NULL_MESSAGE(cam, arducam_last_error());
    arducam_id_t id;
    if (!arducam_reset(cam) || !arducam_sensor_id(cam, &id)) {
        arducam_close(cam);
        return NULL;
    }
    return cam;
}

static uint8_t sensor_reg(arducam_t *cam, uint8_t reg)
{
    uint8_t value = 0;
    TEST_ASSERT_TRUE_MESSAGE(arducam_sensor_read(cam, ARDUCAM_BANK_SENSOR, reg, &value), arducam_last_error());
    return value;
}

TEST_CASE("arducam: mains 60 makes the frame fit four flickers at half the clock", "[arducam]")
{
    arducam_t *cam = open_attached();
    if (cam == NULL) {
        TEST_IGNORE_MESSAGE("no camera attached");
    }
    arducam_tune_t tune = { .gain_max = 8, .slow = 2, .awb = ARDUCAM_AWB_AUTO, .mains = 60 };
    arducam_status_t st;
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_tune(cam, &tune), arducam_last_error());
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_mode(cam, ARDUCAM_FORMAT_YUYV, 160, 120), arducam_last_error());
    TEST_ASSERT_TRUE(arducam_get_status(cam, &st));
    /* 21168 lines a second: 88.2 lines in 1/120 s, and 4 x 88.2 + 1 = 354. */
    TEST_ASSERT_EQUAL(354, st.frame_lines);
    TEST_ASSERT_EQUAL(1411, st.flicker_x16);
    TEST_ASSERT_EQUAL(21168, st.line_hz);
    TEST_ASSERT_EQUAL_HEX8(0x12, sensor_reg(cam, 0x46));       /* 18 lines added */
    TEST_ASSERT_EQUAL_HEX8(0x00, sensor_reg(cam, 0x47));
    TEST_ASSERT_EQUAL_HEX8(0x58, sensor_reg(cam, 0x50));       /* one flicker: 88 lines */
    TEST_ASSERT_EQUAL_HEX8(0x38, sensor_reg(cam, 0x0C));       /* 60 Hz, as given */
    TEST_ASSERT_EQUAL_HEX8(0x03, sensor_reg(cam, 0x5A) & 0x0F);    /* up to 4 flickers */
    TEST_ASSERT_EQUAL_HEX8(0x01, sensor_reg(cam, 0x13) & 0x01);    /* the sensor sets the exposure */
    /* 5 % fewer pictures than the 31 of a frame of 336 lines. */
    TEST_ASSERT_INT_WITHIN(8, 30, arducam_vsync_count(cam, 1000));
    /* The measurement must find about the line rate the driver assumes. */
    int32_t hz = arducam_measure_line_rate(cam, 3000);
    TEST_ASSERT_TRUE_MESSAGE(hz > 0, arducam_last_error());
    TEST_ASSERT_INT_WITHIN(2000, 21168, hz);

    /* A measured line rate replaces the driver's: 20160 gives 84 lines and a frame of 337. */
    tune.line_hz = 20160;
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_tune(cam, &tune), arducam_last_error());
    TEST_ASSERT_TRUE(arducam_get_status(cam, &st));
    TEST_ASSERT_EQUAL(337, st.frame_lines);
    TEST_ASSERT_EQUAL_HEX8(0x01, sensor_reg(cam, 0x46));
    TEST_ASSERT_EQUAL_HEX8(0x54, sensor_reg(cam, 0x50));

    /* Back to 0: the frame has its own length again and the sensor looks for itself. */
    tune.mains = 0;
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_tune(cam, &tune), arducam_last_error());
    TEST_ASSERT_TRUE(arducam_get_status(cam, &st));
    TEST_ASSERT_EQUAL(336, st.frame_lines);
    TEST_ASSERT_EQUAL(0, st.flicker_x16);
    TEST_ASSERT_EQUAL_HEX8(0x00, sensor_reg(cam, 0x46));
    TEST_ASSERT_EQUAL_HEX8(0x3A, sensor_reg(cam, 0x0C));
    arducam_close(cam);
}

TEST_CASE("arducam: the driver sets the exposure in whole flickers when asked", "[arducam]")
{
    arducam_t *cam = open_attached();
    if (cam == NULL) {
        TEST_IGNORE_MESSAGE("no camera attached");
    }
    const arducam_tune_t tune = { .gain_max = 8, .slow = 2, .awb = ARDUCAM_AWB_AUTO, .mains = 60,
                                  .ae = ARDUCAM_AE_FLICKERS };
    arducam_status_t st;
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_tune(cam, &tune), arducam_last_error());
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_mode(cam, ARDUCAM_FORMAT_YUYV, 160, 120), arducam_last_error());
    /* The sensor's own exposure control is off, its gain control on. */
    TEST_ASSERT_EQUAL_HEX8(0x04, sensor_reg(cam, 0x13) & 0x05);
    for (int i = 0; i < 12; i++) {
        uint32_t bytes = 0;
        TEST_ASSERT_TRUE_MESSAGE(arducam_capture(cam, 1000, &bytes), arducam_last_error());
        TEST_ASSERT_TRUE(arducam_get_status(cam, &st));
        /* Whatever the light: whole flickers, or less than one. */
        if (st.flickers > 0) {
            TEST_ASSERT_EQUAL((st.flickers * st.flicker_x16 + 8) / 16, st.exposure);
        } else {
            TEST_ASSERT_TRUE(st.exposure < 88);
        }
        TEST_ASSERT_TRUE(st.gain_x16 >= 16 && st.gain_x16 <= 8 * 16);
    }
    arducam_close(cam);
}

TEST_CASE("arducam: denoise filters small YUYV pictures and gives its memory back", "[arducam]")
{
    static uint32_t piece[2048 / 4];
    diag_heap_t before, with, after;
    arducam_t *cam = open_attached();
    if (cam == NULL) {
        TEST_IGNORE_MESSAGE("no camera attached");
    }
    arducam_tune_t tune = { .gain_max = 8, .slow = 2, .awb = ARDUCAM_AWB_AUTO, .denoise = 1 };
    arducam_status_t st;
    diag_get_heap(&before);
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_tune(cam, &tune), arducam_last_error());
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_mode(cam, ARDUCAM_FORMAT_YUYV, 160, 120), arducam_last_error());
    TEST_ASSERT_TRUE(arducam_get_status(cam, &st));
    TEST_ASSERT_EQUAL(1, st.denoise);
    diag_get_heap(&with);
    TEST_ASSERT_UINT32_WITHIN(600, ARDUCAM_DENOISE_MAX_BYTES, before.free - with.free);
    uint8_t *filtered = malloc(ARDUCAM_DENOISE_MAX_BYTES);
    TEST_ASSERT_NOT_NULL(filtered);
    for (int picture = 0; picture < 3; picture++) {
        uint32_t bytes = 0;
        TEST_ASSERT_TRUE_MESSAGE(arducam_capture(cam, 1000, &bytes), arducam_last_error());
        TEST_ASSERT_EQUAL_UINT32(ARDUCAM_DENOISE_MAX_BYTES, bytes);
        for (uint32_t at = 0; at < bytes; at += sizeof(piece)) {
            uint32_t n = bytes - at < sizeof(piece) ? bytes - at : sizeof(piece);
            TEST_ASSERT_TRUE(arducam_fifo_read(cam, (uint8_t *)piece, sizeof(piece)));
            memcpy(filtered + at, piece, n);
        }
    }
    /* The third picture again, as the sensor sent it: the filter is switched
     * off and the camera's memory read from its start. The filter moved
     * bytes, each by 8 counts at most (three quarters of a difference of 11). */
    tune.denoise = 0;
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_tune(cam, &tune), arducam_last_error());
    TEST_ASSERT_TRUE(arducam_fifo_rewind(cam));
    uint32_t moved = 0, furthest = 0;
    for (uint32_t at = 0; at < ARDUCAM_DENOISE_MAX_BYTES; at += sizeof(piece)) {
        uint32_t n = ARDUCAM_DENOISE_MAX_BYTES - at < sizeof(piece) ? ARDUCAM_DENOISE_MAX_BYTES - at : sizeof(piece);
        TEST_ASSERT_TRUE(arducam_fifo_read(cam, (uint8_t *)piece, sizeof(piece)));
        for (uint32_t i = 0; i < n; i++) {
            int d = (int)((const uint8_t *)piece)[i] - (int)filtered[at + i];
            uint32_t a = (uint32_t)(d < 0 ? -d : d);
            moved += a > 0 ? 1 : 0;
            furthest = a > furthest ? a : furthest;
        }
    }
    free(filtered);
    TEST_ASSERT_TRUE(moved > ARDUCAM_DENOISE_MAX_BYTES / 20);
    TEST_ASSERT_TRUE(furthest <= 8);
    TEST_ASSERT_TRUE(arducam_get_status(cam, &st));
    TEST_ASSERT_EQUAL(0, st.denoise);
    tune.denoise = 1;
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_tune(cam, &tune), arducam_last_error());
    /* A picture too large for it is not filtered, and the memory is free again. */
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_mode(cam, ARDUCAM_FORMAT_YUYV, 320, 240), arducam_last_error());
    TEST_ASSERT_TRUE(arducam_get_status(cam, &st));
    TEST_ASSERT_EQUAL(0, st.denoise);
    diag_get_heap(&after);
    TEST_ASSERT_UINT32_WITHIN(600, before.free, after.free);
    /* Nor is JPEG. */
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_mode(cam, ARDUCAM_FORMAT_JPEG, 320, 240), arducam_last_error());
    TEST_ASSERT_TRUE(arducam_get_status(cam, &st));
    TEST_ASSERT_EQUAL(0, st.denoise);
    arducam_close(cam);
}

TEST_CASE("arducam: JPEG starts with its own limits until limits are set", "[arducam]")
{
    arducam_t *cam = open_attached();
    if (cam == NULL) {
        TEST_IGNORE_MESSAGE("no camera attached");
    }
    arducam_tune_t tune;
    arducam_status_t st;
    /* JPEG: half the clock, whole flickers of 60 Hz lamps, exposure by the driver. */
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_mode(cam, ARDUCAM_FORMAT_JPEG, 640, 480), arducam_last_error());
    arducam_get_tune(cam, &tune);
    TEST_ASSERT_EQUAL(2, tune.slow);
    TEST_ASSERT_EQUAL(60, tune.mains);
    TEST_ASSERT_EQUAL(ARDUCAM_AE_FLICKERS, tune.ae);
    TEST_ASSERT_EQUAL(8, tune.gain_max);
    TEST_ASSERT_TRUE(arducam_get_status(cam, &st));
    TEST_ASSERT_EQUAL(2, st.clock_div);
    /* 672 lines are 7.6 flickers of 88.2 lines: the frame is made 8 long. */
    TEST_ASSERT_EQUAL(1411, st.flicker_x16);
    TEST_ASSERT_UINT32_WITHIN(1, 706, st.frame_lines);
    TEST_ASSERT_EQUAL_HEX8(0x04, sensor_reg(cam, 0x13) & 0x05);
    /* YUYV: the sensor's own control at its full clock, as before. */
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_mode(cam, ARDUCAM_FORMAT_YUYV, 160, 120), arducam_last_error());
    arducam_get_tune(cam, &tune);
    TEST_ASSERT_EQUAL(1, tune.slow);
    TEST_ASSERT_EQUAL(0, tune.mains);
    TEST_ASSERT_EQUAL(ARDUCAM_AE_SENSOR, tune.ae);
    TEST_ASSERT_EQUAL_HEX8(0x05, sensor_reg(cam, 0x13) & 0x05);
    /* Limits that were set hold for both formats. */
    const arducam_tune_t own = { .gain_max = 4, .slow = 1, .awb = ARDUCAM_AWB_AUTO };
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_tune(cam, &own), arducam_last_error());
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_mode(cam, ARDUCAM_FORMAT_JPEG, 640, 480), arducam_last_error());
    arducam_get_tune(cam, &tune);
    TEST_ASSERT_EQUAL(1, tune.slow);
    TEST_ASSERT_EQUAL(0, tune.mains);
    TEST_ASSERT_EQUAL(4, tune.gain_max);
    TEST_ASSERT_EQUAL_HEX8(0x05, sensor_reg(cam, 0x13) & 0x05);
    arducam_close(cam);
}

TEST_CASE("arducam: a picture can be started and waited for in two calls", "[arducam]")
{
    arducam_t *cam = open_attached();
    if (cam == NULL) {
        TEST_IGNORE_MESSAGE("no camera attached");
    }
    uint32_t bytes = 7;
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_mode(cam, ARDUCAM_FORMAT_YUYV, 160, 120), arducam_last_error());
    /* Nothing was started. */
    TEST_ASSERT_FALSE(arducam_capture_wait(cam, 1000, &bytes));
    TEST_ASSERT_EQUAL(0, bytes);
    TEST_ASSERT_NOT_NULL(strstr(arducam_last_error(), "arducam_capture_start"));
    for (int i = 0; i < 3; i++) {
        TEST_ASSERT_TRUE_MESSAGE(arducam_capture_start(cam), arducam_last_error());
        TEST_ASSERT_TRUE_MESSAGE(arducam_capture_wait(cam, 1000, &bytes), arducam_last_error());
        TEST_ASSERT_EQUAL(160 * 120 * 2, bytes);
        /* One wait for each start. */
        TEST_ASSERT_FALSE(arducam_capture_wait(cam, 1000, NULL));
    }
    /* A picture of the format before is not handed out. */
    TEST_ASSERT_TRUE_MESSAGE(arducam_capture_start(cam), arducam_last_error());
    TEST_ASSERT_TRUE_MESSAGE(arducam_set_mode(cam, ARDUCAM_FORMAT_YUYV, 160, 120), arducam_last_error());
    TEST_ASSERT_FALSE(arducam_capture_wait(cam, 1000, &bytes));
    /* The call that does both still works. */
    TEST_ASSERT_TRUE_MESSAGE(arducam_capture(cam, 1000, &bytes), arducam_last_error());
    TEST_ASSERT_EQUAL(160 * 120 * 2, bytes);
    arducam_close(cam);
}
