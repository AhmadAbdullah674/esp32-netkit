/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * 14_camera_probe - is the Arducam Mini 2MP Plus wired correctly?
 *
 * Checks the camera step by step and says what to look at when a step
 * fails: the I2C bus, the sensor, the SPI bus, the ArduChip, a picture
 * of colour bars as YUYV, a real picture as JPEG, reading the FIFO, and
 * the fastest clocks that work without an error. Needs no Wi-Fi.
 *
 *   ./run.sh 14_camera_probe
 *
 * Wiring, in the order of the camera's header:
 *   CS 5, MOSI 23, MISO 19, SCK 18, GND, VCC to 3V3, SDA 21, SCL 22
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "arducam.h"
#include "osal.h"

#define PIN_CS      5
#define PIN_MOSI    23
#define PIN_MISO    19
#define PIN_SCK     18
#define PIN_SDA     21
#define PIN_SCL     22

#define SAMPLE      4096        /* bytes of the picture used to compare reads */

static const uint32_t SPI_HZ[] = { 1000000, 2000000, 4000000, 8000000 };
static const uint32_t I2C_HZ[] = { 100000, 400000 };
#define COUNT(a)    ((int)(sizeof(a) / sizeof((a)[0])))

static uint32_t s_ref[SAMPLE / 4], s_buf[SAMPLE / 4];   /* uint32_t: aligned for SPI */
static int s_failed;

static void result(bool ok, const char *step, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static void result(bool ok, const char *step, const char *fmt, ...)
{
    va_list ap;
    printf("%-4s %-16s ", ok ? "OK" : "FAIL", step);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    if (!ok) {
        s_failed++;
    }
}

static bool check_i2c(arducam_t *cam)
{
    uint8_t found[8];
    int n = arducam_i2c_scan(cam, found, COUNT(found));
    if (n < 0) {
        result(false, "I2C bus", "%s", arducam_last_error());
        return false;
    }
    char list[48] = "";
    bool sensor = false;
    for (int i = 0; i < n && i < COUNT(found); i++) {
        snprintf(list + strlen(list), sizeof(list) - strlen(list), " 0x%02X", found[i]);
        sensor = sensor || found[i] == ARDUCAM_SENSOR_ADDR;
    }
    result(sensor, "I2C bus", "%d device(s):%s%s", n, list,
           sensor ? "" : " - none at 0x30: check VCC, GND, SDA and SCL");
    if (!sensor) {
        return false;
    }
    arducam_id_t id = { 0 };
    bool ok = arducam_sensor_id(cam, &id);
    if (ok) {
        result(true, "sensor", "OV2640, maker 0x%04X, product 0x%02X, version 0x%02X",
               id.maker, id.product, id.version);
    } else {
        result(false, "sensor", "%s", arducam_last_error());
    }
    return ok;
}

static bool check_spi(arducam_t *cam)
{
    /* The slowest clock first. Mode 0 is the documented one; the others
     * are tried only to tell a wrong mode from wrong wiring. */
    for (int mode = 0; mode < 4; mode++) {
        if (arducam_spi_set(cam, SPI_HZ[0], mode) && arducam_chip_errors(cam, 64) == 0) {
            uint8_t rev = 0;
            arducam_chip_read(cam, ARDUCAM_REG_REVISION, &rev);
            result(true, "SPI bus", "ArduChip revision 0x%02X answers in mode %d at %u Hz",
                   rev, mode, (unsigned)arducam_spi_hz(cam));
            return true;
        }
    }
    arducam_spi_set(cam, SPI_HZ[0], 0);
    arducam_check_chip(cam, 64);
    result(false, "SPI bus", "%s", arducam_last_error());
    return false;
}

/* How many pictures a second the sensor sends, counted over one second. */
static void report_rate(arducam_t *cam, const char *step)
{
    int vsync = arducam_vsync_count(cam, 1000);
    result(vsync > 0, step, "%d picture start(s) seen in 1 s%s", vsync,
           vsync > 0 ? "" : " - the sensor is not running");
}

static bool take(arducam_t *cam, const char *step, uint32_t *bytes)
{
    uint64_t start = osal_time_ms();
    if (!arducam_capture(cam, 3000, bytes)) {
        result(false, step, "%s", arducam_last_error());
        return false;
    }
    printf("     %-16s %u bytes in the FIFO after %u ms\n", step,
           (unsigned)*bytes, (unsigned)(osal_time_ms() - start));
    return true;
}

/* Colour bars as 160 x 120 YUYV: the length is known, and the bytes show
 * the order in which the ArduChip hands out Y, U and V. Taken once for
 * each setting of the ArduChip's timing register (bit 1: the level of
 * VSYNC, bit 3: the edge of the pixel clock), to find the one that fits
 * this sensor. Returns that setting, or -1 if none gave a whole picture. */
static int check_yuyv(arducam_t *cam)
{
    enum { W = 160, H = 120, LINE = W * 2 };
    static const uint8_t TIMING[] = { 0x02, 0x00, 0x0A, 0x08 };
    uint8_t *line = (uint8_t *)s_buf;
    int good = -1;
    if (!arducam_set_mode(cam, ARDUCAM_FORMAT_YUYV, W, H) || !arducam_test_pattern(cam, true)) {
        result(false, "YUYV set-up", "%s", arducam_last_error());
        return -1;
    }
    osal_sleep_ms(300);
    report_rate(cam, "YUYV rate");
    for (int t = 0; t < COUNT(TIMING); t++) {
        uint32_t bytes = 0;
        char step[20];
        snprintf(step, sizeof(step), "timing 0x%02X", TIMING[t]);
        if (!arducam_chip_write(cam, ARDUCAM_REG_TIMING, TIMING[t]) || !take(cam, step, &bytes)) {
            continue;
        }
        if (bytes == W * H * 2 && good < 0) {
            good = TIMING[t];
        }
        for (int y = 0; y <= H / 2 && bytes >= LINE * (H / 2 + 1); y++) {
            if (!arducam_fifo_read(cam, line, LINE)) {
                result(false, "YUYV read", "%s", arducam_last_error());
                return good;
            }
            if (y == 0 || y == H / 2) {
                printf("       line %3d, first 8 bytes:", y);
                for (int i = 0; i < 8; i++) {
                    printf(" %02X", line[i]);
                }
                printf("\n       4 bytes in each of 8 bars:");
                for (int bar = 0; bar < 8; bar++) {
                    const uint8_t *px = line + (bar * (W / 8) + W / 16) * 2;
                    printf(" %02X%02X%02X%02X", px[0], px[1], px[2], px[3]);
                }
                printf("\n");
            }
        }
    }
    result(good >= 0, "YUYV length", "%d bytes expected for %d x %d; timing %s", W * H * 2, W, H,
           good >= 0 ? "found" : "not found");
    return good;
}

/* A real picture as 320 x 240 JPEG: it must start with FF D8 and hold the
 * end mark FF D9. Leaves the picture in the FIFO. */
static bool check_jpeg(arducam_t *cam, uint8_t timing, uint32_t *bytes)
{
    uint8_t *buf = (uint8_t *)s_buf;
    if (!arducam_set_mode(cam, ARDUCAM_FORMAT_JPEG, 320, 240) ||
        !arducam_chip_write(cam, ARDUCAM_REG_TIMING, timing)) {
        result(false, "JPEG set-up", "%s", arducam_last_error());
        return false;
    }
    osal_sleep_ms(300);
    report_rate(cam, "JPEG rate");
    if (!take(cam, "JPEG capture", bytes)) {
        return false;
    }
    long start = -1, end = -1;
    uint8_t last = 0;
    for (uint32_t at = 0; at < *bytes; at += SAMPLE) {
        size_t n = *bytes - at < SAMPLE ? *bytes - at : SAMPLE;
        if (!arducam_fifo_read(cam, buf, (n + 3) & ~(size_t)3)) {
            result(false, "JPEG read", "%s", arducam_last_error());
            return false;
        }
        if (at == 0) {
            printf("     first bytes:    ");
            for (int i = 0; i < 16; i++) {
                printf(" %02X", buf[i]);
            }
            printf("\n");
        }
        for (size_t i = 0; i < n; i++) {
            if (last == 0xFF && buf[i] == 0xD8 && start < 0) {
                start = (long)(at + i) - 1;
            }
            if (last == 0xFF && buf[i] == 0xD9) {
                end = (long)(at + i) + 1;
            }
            last = buf[i];
        }
    }
    result(start == 0 && end > 0, "JPEG marks", "start mark at byte %ld, end mark ends at byte %ld of %u",
           start, end, (unsigned)*bytes);
    return true;
}

/* Reads the start of the picture again and counts the bytes that differ
 * from the first read. -1 if the bus call failed. */
static int reread_errors(arducam_t *cam, size_t len, size_t piece)
{
    uint8_t *buf = (uint8_t *)s_buf;
    if (!arducam_fifo_rewind(cam)) {
        return -1;
    }
    for (size_t at = 0; at < len; at += piece) {
        if (!arducam_fifo_read(cam, buf + at, len - at < piece ? len - at : piece)) {
            return -1;
        }
    }
    int errors = 0;
    for (size_t i = 0; i < len; i++) {
        errors += buf[i] != ((uint8_t *)s_ref)[i];
    }
    return errors;
}

static bool check_fifo(arducam_t *cam, size_t len)
{
    const uint8_t *ref = (const uint8_t *)s_ref;
    if (!arducam_fifo_rewind(cam) || !arducam_fifo_read(cam, (uint8_t *)s_ref, len)) {
        result(false, "FIFO read", "%s", arducam_last_error());
        return false;
    }
    bool flat = true;
    for (size_t i = 1; i < len; i++) {
        flat = flat && ref[i] == ref[0];
    }
    if (flat) {
        result(false, "FIFO read", "all %u bytes are 0x%02X: no picture data arrives", (unsigned)len, ref[0]);
        return false;
    }
    int again = reread_errors(cam, len, len);
    result(again == 0, "FIFO rewind", "%d of %u bytes differ when read a second time", again, (unsigned)len);
    int pieces = reread_errors(cam, len, 256);
    result(pieces == 0, "FIFO in pieces", "%d of %u bytes differ when read 256 at a time", pieces, (unsigned)len);
    return again == 0;
}

static uint32_t sweep_spi(arducam_t *cam, size_t len, int mode)
{
    uint32_t best = 0;
    for (int i = 0; i < COUNT(SPI_HZ); i++) {
        if (!arducam_spi_set(cam, SPI_HZ[i], mode)) {
            result(false, "SPI clock", "%s", arducam_last_error());
            continue;
        }
        int reg = arducam_chip_errors(cam, 256);
        int fifo = len > 0 ? reread_errors(cam, len, len) : 0;
        bool ok = reg == 0 && fifo == 0;
        printf("     SPI %8u Hz: %d of 256 register errors, %d of %u FIFO byte errors\n",
               (unsigned)arducam_spi_hz(cam), reg, fifo, (unsigned)len);
        if (ok && best == SPI_HZ[i] / 2) {
            best = SPI_HZ[i];       /* only while every slower clock worked too */
        } else if (ok && i == 0) {
            best = SPI_HZ[0];
        }
    }
    arducam_spi_set(cam, best != 0 ? best : SPI_HZ[0], mode);
    return best;
}

static uint32_t sweep_i2c(arducam_t *cam)
{
    uint32_t best = 0;
    for (int i = 0; i < COUNT(I2C_HZ); i++) {
        int errors = 0;
        if (!arducam_i2c_set(cam, I2C_HZ[i])) {
            errors = 100;
        }
        for (int n = 0; n < 100 && errors < 100; n++) {
            arducam_id_t id;
            errors += !arducam_sensor_id(cam, &id);
        }
        printf("     I2C %8u Hz: %d of 100 identity reads failed\n", (unsigned)I2C_HZ[i], errors);
        if (errors == 0 && (i == 0 || best == I2C_HZ[i - 1])) {
            best = I2C_HZ[i];
        }
    }
    arducam_i2c_set(cam, best != 0 ? best : I2C_HZ[0]);
    return best;
}

void app_main(void)
{
    arducam_config_t cfg = {
        .pin_cs = PIN_CS, .pin_mosi = PIN_MOSI, .pin_miso = PIN_MISO, .pin_sck = PIN_SCK,
        .pin_sda = PIN_SDA, .pin_scl = PIN_SCL,
        .spi_hz = SPI_HZ[0], .i2c_hz = I2C_HZ[0],
    };
    printf("\nCAMERA PROBE: Arducam Mini 2MP Plus\n");
    arducam_t *cam = arducam_open(&cfg);
    if (cam == NULL) {
        printf("FAIL open: %s\nCAMERA PROBE FAILED\n", arducam_last_error());
        return;
    }

    bool i2c_ok = check_i2c(cam);
    bool spi_ok = check_spi(cam);
    uint32_t bytes = 0;
    size_t len = 0;
    if (spi_ok && i2c_ok) {
        if (!arducam_reset(cam)) {
            result(false, "reset", "%s", arducam_last_error());
        } else {
            int timing = check_yuyv(cam);
            if (check_jpeg(cam, timing >= 0 ? (uint8_t)timing : 0x00, &bytes)) {
                len = bytes < SAMPLE ? (bytes & ~(size_t)3) : SAMPLE;
                if (!check_fifo(cam, len)) {
                    len = 0;        /* nothing to compare the clocks with */
                }
            }
        }
    }

    printf("Clocks:\n");
    uint32_t spi_best = spi_ok ? sweep_spi(cam, len, 0) : 0;
    uint32_t i2c_best = i2c_ok ? sweep_i2c(cam) : 0;
    printf("     fastest without an error: SPI %u Hz, I2C %u Hz\n", (unsigned)spi_best, (unsigned)i2c_best);

    arducam_close(cam);
    if (s_failed == 0) {
        printf("CAMERA PROBE PASSED\n");
    } else {
        printf("CAMERA PROBE FAILED (%d step(s))\n", s_failed);
    }
}
