/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * arducam - driver for the Arducam Mini 2MP Plus camera board.
 *
 * The board has three parts:
 *
 *     OV2640 sensor --pixels--> ArduChip --> 8 MB frame memory (FIFO)
 *          ^                       ^
 *          | I2C (settings)        | SPI (commands, and the picture out)
 *
 * The ArduChip takes the picture from the sensor and stores it. This
 * device only says "take one" and then reads the bytes out of the FIFO
 * over SPI, as slowly as it likes and in pieces of any size. No whole
 * picture is ever held in this device's memory.
 *
 * Typical use:
 *
 *     arducam_config_t cfg = {
 *         .pin_cs = 5, .pin_mosi = 23, .pin_miso = 19, .pin_sck = 18,
 *         .pin_sda = 21, .pin_scl = 22,
 *     };
 *     arducam_t *cam = arducam_open(&cfg);
 *     arducam_id_t id;
 *     uint32_t bytes;
 *     if (cam == NULL || !arducam_check_chip(cam, 16) || !arducam_sensor_id(cam, &id)) {
 *         printf("camera: %s\n", arducam_last_error());
 *         return;
 *     }
 *     if (arducam_set_mode(cam, ARDUCAM_FORMAT_JPEG, 320, 240) &&
 *         arducam_capture(cam, 2000, &bytes)) {
 *         while (bytes > 0) {
 *             size_t n = bytes < sizeof(buf) ? bytes : sizeof(buf);
 *             arducam_fifo_read(cam, buf, n);          // the next n bytes
 *             bytes -= n;
 *         }
 *     }
 *     arducam_close(cam);
 *
 * This version covers the two buses, the identity of both chips, picture
 * size and format, one capture and reading the FIFO, and limits for the
 * sensor's exposure, gain and white balance (arducam_set_tune()).
 *
 * Recommended settings. All were measured on an ESP32 DevKit V1 with
 * jumper wires, in December 2026; "not tried" means exactly that.
 *
 *   Wiring       CS 5, MOSI 23, MISO 19, SCK 18, SDA 21, SCL 22, VCC to
 *                3V3. These are the SPI pins the ESP32 drives directly.
 *                Check a new wiring with examples/14_camera_probe.
 *   spi_hz       ARDUCAM_SPI_MAX_HZ (8 MHz): no wrong byte in any test.
 *                Leave it at 0 (4 MHz) only if the probe reports errors.
 *   i2c_hz       400000: 100 of 100 reads without a failure. 0 gives
 *                100 kHz, which is as good; set-up then takes longer.
 *
 *   Which format and size:
 *
 *   to do this                    use            a picture   the sensor sends
 *   ----------------------------  -------------  ----------  ----------------
 *   look at pictures, send them   JPEG 640x480   10 to 19 KB 31 a second (*)
 *   over Wi-Fi, store them        JPEG 800x600   about 24 KB 32 a second (*)
 *   work on the pixels, small     YUYV 160x120   38400 B     63 a second
 *   work on the pixels, medium    YUYV 320x240   153600 B    31 a second
 *   work on the pixels, large     YUYV 640x480   614400 B    8 a second
 *
 *   (*) with `slow` 1. JPEG starts with `slow` 2 (ARDUCAM_TUNE_JPEG_DEFAULT),
 *       at which the sensor sends half as many.
 *
 *   - Prefer JPEG unless the pixels themselves are needed. It is the only
 *     format above 640 x 480, and the only one that goes over Wi-Fi at a
 *     useful size: 640 x 480 reached a viewer 9.3 times a second (at
 *     `slow` 1; at `slow` 2 a viewer gets every second picture of the
 *     sensor's 15, and 800 x 600 reached one 7.1 to 7.4 times) and
 *     YUYV of 160 x 120 4 times a second; YUYV of 320 x 240 should get
 *     through about once a second (an estimate from its size).
 *   - YUYV sizes between those in the table work too (240 x 180 and
 *     480 x 360 were tried) and get the rate of the next larger one.
 *     JPEG above 800 x 600 was not tried.
 *   - Reading takes at least 1 s for each MB at 8 MHz: 38 ms for YUYV of
 *     160 x 120, 0.6 s for 640 x 480 (calculated).
 *
 *   Calls:
 *   - arducam_capture(): a timeout of 1000 ms is enough at every size
 *     (the slowest setting sends a picture every 125 ms).
 *   - After arducam_set_mode(), wait before the first picture that
 *     matters: the sensor first has to find the exposure. The tests
 *     here waited 0.3 s for JPEG and 2.5 s for YUYV; how long it really
 *     needs was not measured.
 *   - arducam_fifo_read(): a buffer whose address and length are
 *     divisible by 4, for example a uint32_t array of 2048 bytes. Any
 *     size up to the picture's works; no picture has to fit in memory.
 *
 *   Exposure, gain and white balance are the sensor's own. In room
 *   light YUYV pictures show thin tinted horizontal lines (the sensor's
 *   noise) unless its clock is slowed: call arducam_set_tune() with
 *   slow 2 (1 tinted row a picture in place of 13 at 160 x 120, and
 *   31 pictures a second in place of 63) or slow 4 (0.1, 16 a second).
 *   Leave gain_max at 8, ae_level at 0 and awb on ARDUCAM_AWB_AUTO
 *   unless the pictures give a reason. More light helps as well.
 *
 *   Not yet run on a camera (written in December 2026 from the sensor's
 *   documents, with the logic tried on a computer): `mains` 50 or 60,
 *   which makes the exposure last whole flickers of the lamps; `ae`
 *   ARDUCAM_AE_FLICKERS, for the case that the sensor does not do that by
 *   itself; `denoise`, which mixes each small YUYV picture with the one
 *   before it; and ARDUCAM_AWB_HOLD. All are off unless asked for.
 *
 *   Do not write the sensor's clock register (0x11) yourself. Faster
 *   than this driver sets it, YUYV pictures arrive with wrong bytes;
 *   divided by 8 (value 0x07), the sensor stopped taking register writes.
 *
 * A camera is used by one task. One camera can be open at a time.
 * A call that returns false, NULL or a negative number leaves the reason
 * in arducam_last_error().
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The fastest SPI clock the ArduChip is specified for. */
#define ARDUCAM_SPI_MAX_HZ      8000000u

/* Used when the configuration leaves the clocks at 0. */
#define ARDUCAM_SPI_DEFAULT_HZ  4000000u
#define ARDUCAM_I2C_DEFAULT_HZ  100000u

/* The I2C address of the OV2640, without the read/write bit. */
#define ARDUCAM_SENSOR_ADDR     0x30

/* The OV2640 has two sets of registers. Register 0xFF selects one. */
#define ARDUCAM_BANK_DSP        0
#define ARDUCAM_BANK_SENSOR     1

/* Registers of the ArduChip, for arducam_chip_read() and _write(). */
#define ARDUCAM_REG_TEST        0x00    /* holds what is written to it */
#define ARDUCAM_REG_FRAMES      0x01    /* pictures to take for one start, minus one */
#define ARDUCAM_REG_TIMING      0x03    /* polarity of the sensor's signals */
#define ARDUCAM_REG_FIFO        0x04    /* clear, start, rewind */
#define ARDUCAM_REG_GPIO        0x06    /* sensor reset, standby, power */
#define ARDUCAM_REG_RESET       0x07    /* bit 7 resets the ArduChip */
#define ARDUCAM_REG_REVISION    0x40
#define ARDUCAM_REG_STATUS      0x41    /* bit 0 VSYNC, bit 3 capture done */
#define ARDUCAM_REG_FIFO_SIZE   0x42    /* three registers, lowest byte first */

typedef struct {
    int pin_cs, pin_mosi, pin_miso, pin_sck;    /* SPI, GPIO numbers */
    int pin_sda, pin_scl;                       /* I2C, GPIO numbers */
    uint32_t spi_hz;        /* 0: ARDUCAM_SPI_DEFAULT_HZ */
    uint32_t i2c_hz;        /* 0: ARDUCAM_I2C_DEFAULT_HZ */
} arducam_config_t;

/* What the OV2640 says about itself. */
typedef struct {
    uint16_t maker;         /* 0x7FA2 for OmniVision */
    uint8_t product;        /* 0x26 for the OV2640 */
    uint8_t version;        /* 0x41 or 0x42 */
} arducam_id_t;

typedef struct arducam arducam_t;

/* Why the last call failed, in plain words. */
const char *arducam_last_error(void);

/*
 * Set up both buses. Nothing is sent to the camera yet, so this succeeds
 * with no camera attached. Returns NULL if a pin is not usable, the buses
 * are taken, or memory is short.
 */
arducam_t *arducam_open(const arducam_config_t *config);

/* Release both buses and the memory. NULL is allowed. */
void arducam_close(arducam_t *cam);

/* ---- The buses --------------------------------------------------------- */

/*
 * Ask every I2C address from 0x08 to 0x77 whether a device is there.
 * Writes up to `max` addresses to `found` and returns how many answered,
 * which can be more than `max`. Returns -1 if the bus itself does not
 * work: a line that stays low, or no pull-up resistors.
 */
int arducam_i2c_scan(arducam_t *cam, uint8_t *found, int max);

/* Change the I2C clock. False if the bus does not accept it. */
bool arducam_i2c_set(arducam_t *cam, uint32_t hz);

/*
 * Change the SPI clock and mode (0 to 3). The ArduChip is documented for
 * mode 0 and at most ARDUCAM_SPI_MAX_HZ. False if the bus does not
 * accept the values; the old ones then stay.
 */
bool arducam_spi_set(arducam_t *cam, uint32_t hz, int mode);

/* The SPI clock the bus really runs at, which can be lower than asked for. */
uint32_t arducam_spi_hz(arducam_t *cam);

/* ---- Registers --------------------------------------------------------- */

/* One register of the ArduChip, over SPI. False if the bus call failed;
 * SPI has no acknowledge, so a missing chip reads as 0x00 or 0xFF. */
bool arducam_chip_read(arducam_t *cam, uint8_t reg, uint8_t *value);
bool arducam_chip_write(arducam_t *cam, uint8_t reg, uint8_t value);

/* One register of the OV2640, over I2C. bank: ARDUCAM_BANK_DSP or
 * ARDUCAM_BANK_SENSOR. False if the sensor did not acknowledge within
 * 100 ms. */
bool arducam_sensor_read(arducam_t *cam, int bank, uint8_t reg, uint8_t *value);
bool arducam_sensor_write(arducam_t *cam, int bank, uint8_t reg, uint8_t value);

/* ---- Checks ------------------------------------------------------------ */

/*
 * Write changing values to the ArduChip's test register and read them
 * back, `rounds` times. Returns the number of wrong answers: 0 means the
 * SPI wiring works at the present clock and mode. -1 if the bus call
 * itself failed.
 */
int arducam_chip_errors(arducam_t *cam, int rounds);

/* The same as a yes or no. False also leaves a hint about the wiring. */
bool arducam_check_chip(arducam_t *cam, int rounds);

/*
 * Read the identity of the sensor. False if it does not answer, or if it
 * is not an OV2640; *id is filled in whenever the sensor answered.
 */
bool arducam_sensor_id(arducam_t *cam, arducam_id_t *id);

/*
 * Reset the ArduChip and the sensor, which returns every register to its
 * value after power-up. Takes about 0.3 s. False if either bus failed.
 */
bool arducam_reset(arducam_t *cam);

/*
 * Count the starts of pictures (VSYNC) that the sensor signals in `ms`
 * milliseconds. 0 means the sensor is not running: no power, no clock, or
 * standby. Returns -1 if the bus call failed. Short pulses can be missed,
 * so the count can be too low.
 */
int arducam_vsync_count(arducam_t *cam, uint32_t ms);

/* ---- Pictures ---------------------------------------------------------- */

typedef enum {
    ARDUCAM_FORMAT_YUYV,    /* width * height * 2 bytes: Y0 U Y1 V for each pair of pixels,
                               each from 0 to 255 (the full range, as in JPEG) */
    ARDUCAM_FORMAT_JPEG,    /* a complete JPEG file; its length differs from picture to picture */
} arducam_format_t;

/*
 * Reset the sensor and set it up for pictures of this size and format.
 * The size must have the shape 4:3, with a width divisible by 4, from
 * 64 x 48 to 1600 x 1200 for JPEG and to 640 x 480 for YUYV. Smaller
 * pictures are the whole view scaled down, not a cut-out. Takes about
 * 0.3 s. The first pictures afterwards are too dark or too bright, until
 * the sensor has found the exposure.
 *
 * The sensor sends JPEG pictures of 640 x 480 and 800 x 600 at 31 or 32 a
 * second, as measured; smaller ones were not measured. For YUYV it
 * is slowed down, more for larger pictures, because the camera board
 * stores wrong bytes when they come too fast: 63 pictures a second at
 * 160 x 120, 31 at 320 x 240 and 8 at 640 x 480, as measured; other
 * widths get the rate of the next larger one of these.
 *
 * Until this has been called once, the sensor sends no pictures and
 * arducam_capture() fails.
 *
 * False if the size is not allowed or the sensor did not answer.
 */
bool arducam_set_mode(arducam_t *cam, arducam_format_t format, int width, int height);

/* ---- Exposure, gain and white balance ---------------------------------- */

typedef enum {
    ARDUCAM_AWB_AUTO,       /* YUYV: this driver balances the colours, from the pictures as
                               they are read (component cam3a): it steers the sensor's red
                               and blue gains until bright surfaces without colour stay
                               without colour. JPEG, where the driver sees no pixels: as
                               ARDUCAM_AWB_SENSOR, unless arducam_calibrate_wb() was called */
    ARDUCAM_AWB_SUNNY,      /* fixed colour gains for these kinds of light, from esp32-camera */
    ARDUCAM_AWB_CLOUDY,
    ARDUCAM_AWB_OFFICE,
    ARDUCAM_AWB_HOME,
    ARDUCAM_AWB_SENSOR,     /* the sensor balances the colours itself. It takes the scene's
                               average for grey, so a large coloured object tints the rest:
                               with two red boxes in view a white wall came out as R 149,
                               G 169, B 158 */
    ARDUCAM_AWB_HOLD,       /* the gains that ARDUCAM_AWB_AUTO arrived at, fixed from now on
                               (those of a room's LED lamps if it never ran). For a scene
                               of one pale colour, such as a beige wall, which the automatic
                               balance cannot tell from a white wall in warm light and
                               slowly turns grey: balance on something white, then hold */
} arducam_awb_t;

typedef enum {
    ARDUCAM_AE_SENSOR,      /* the sensor sets exposure and gain by itself */
    ARDUCAM_AE_FLICKERS,    /* the driver sets the exposure, to whole flickers of the lamps,
                               and the sensor still sets the gain. Needs `mains` 50 or 60.
                               For the case that the sensor's own exposure does not use the
                               lengthened frame of `mains` (arducam_status_t says). In
                               bright light the exposure goes below one flicker. The driver
                               decides once for each arducam_capture(), from the sensor's
                               gain and brightness registers, so it works for JPEG too */
} arducam_ae_t;

/* The largest picture `denoise` works on, in bytes: YUYV of 160 x 120. The
 * driver holds one picture of that size in memory while it is on. */
#define ARDUCAM_DENOISE_MAX_BYTES   38400u

/*
 * Limits for the sensor's own control of exposure, gain and white
 * balance. The sensor does the control; nothing is computed here.
 */
typedef struct {
    int8_t ae_level;        /* brightness the exposure aims for: -2 (dark) to 2 (bright).
                               In one room the mean brightness of the picture was 99, 107,
                               117, 126 and 132 of 255 for -2 to 2 */
    uint8_t gain_max;       /* highest gain: 2, 4, 8, 16, 32, 64 or 128. Lower: a darker
                               picture when the light does not suffice, and a little less
                               noise */
    uint8_t slow;           /* 1, 2 or 4: the sensor's clock divided by this once more. The
                               longest exposure gets that many times longer, and the sensor
                               sends that many times fewer pictures. This is what removes
                               the tinted rows of dim light: 13 rows a picture at 1, 1 at 2
                               and 0.1 at 4, measured at 160 x 120 in room light. The
                               clock is never divided by more than 4 in all, so pictures
                               wider than 160 gain less: YUYV up to 320 wide takes 2 at
                               most, wider YUYV nothing */
    uint8_t awb;            /* arducam_awb_t */
    uint8_t warm;           /* with ARDUCAM_AWB_AUTO and YUYV: 0 makes white surfaces white
                               without any colour; 1 to 4 leave them warmer, as phones show
                               the light of a room's lamps (4 is about what one phone made
                               of a white panel under LED lamps: R 201, G 191, B 179) */
    uint8_t mains;          /* the frequency of the mains power, which the lamps flicker at
                               twice: 50 or 60. The exposure is then to last whole
                               flickers, so that the flicker leaves no moving bands. The
                               driver tells the sensor how many of its lines one flicker
                               lasts and how many flickers fit into a frame. Where the
                               frame is a little short of a whole number (3.8 flickers of
                               60 Hz lamps at 160 x 120 with slow 2), it makes the frame
                               longer by up to an eighth, here by 18 lines to 4 flickers,
                               which costs 5 % of the pictures a second. Where it is not
                               (3.2 flickers of 50 Hz lamps at the same size, 15.2 of
                               60 Hz at 640 x 480), the frame stays and the sensor is told
                               to stop at 3 or 15; whether it does in a dim room is not
                               known, and ARDUCAM_AE_FLICKERS is the way to be sure. 0: the
                               frame keeps its length and the sensor finds out by itself
                               whether 50 or 60 */
    uint8_t ae;             /* arducam_ae_t */
    uint8_t denoise;        /* 1: YUYV pictures up to ARDUCAM_DENOISE_MAX_BYTES have less
                               noise, because each is mixed with the one before it as it
                               is read (component tnr, which says what that does to things
                               that move). Needs that many bytes of memory; without them,
                               and for larger pictures and JPEG, nothing is filtered
                               (arducam_status_t says). White balance still measures the
                               bytes as the sensor sent them */
    uint16_t line_hz;       /* the lines the sensor reads in a second at its undivided
                               clock, for the pictures that are set up, as measured with
                               arducam_measure_line_rate(): 14000 to 27000. 0: the driver's
                               own figure, 21168 for pictures up to 800 wide (63 pictures
                               a second of 336 lines, measured on one board to about 2 %)
                               and 19656 above (an estimate). Only `mains` uses it */
} arducam_tune_t;

/*
 * The limits while arducam_set_tune() was never called: one set for YUYV
 * and one for JPEG, which arducam_set_mode() chooses by the format. After
 * the first arducam_set_tune() the caller's limits hold for both.
 *
 * YUYV: the sensor's own control at its full clock, as the figures in
 * this file were measured.
 *
 * JPEG: half the clock, an exposure of whole flickers of 60 Hz lamps, and
 * the driver sets that exposure. Seen on one board at 800 x 600 in room
 * light: at the full clock the pictures showed more of the sensor's noise
 * than at half the clock, with the same exposure time (33 ms) and gain
 * (1.1); the exposure stood at 4 and at 8 whole flickers (353 and 706
 * lines of a frame of 707) with the sensor's brightness reading inside
 * its window. The sensor then sends 15 pictures a second, not 31. Where
 * the mains has 50 Hz, set `mains` 50: with 60 the lamps leave bands.
 */
#define ARDUCAM_TUNE_DEFAULT        { 0, 8, 1, ARDUCAM_AWB_AUTO, 0, 0, ARDUCAM_AE_SENSOR, 0, 0 }
#define ARDUCAM_TUNE_JPEG_DEFAULT   { 0, 8, 2, ARDUCAM_AWB_AUTO, 0, 60, ARDUCAM_AE_FLICKERS, 0, 0 }

/*
 * Set the limits. They take effect at once if the sensor is set up, and
 * are written again by every later arducam_set_mode(). False if a value
 * is not allowed or the sensor did not answer.
 */
bool arducam_set_tune(arducam_t *cam, const arducam_tune_t *tune);

/* The limits in use: those of the last arducam_set_tune() that returned
 * true. Before that, ARDUCAM_TUNE_DEFAULT, or ARDUCAM_TUNE_JPEG_DEFAULT
 * once arducam_set_mode() has set JPEG up. */
void arducam_get_tune(arducam_t *cam, arducam_tune_t *tune);

/*
 * White balance for JPEG, which is only done when this is called: nothing
 * about JPEG changes for a user who does not call it. In JPEG the driver
 * sees no pixels, so it cannot balance the colours while pictures run.
 * Call it after arducam_set_mode(): it takes small YUYV pictures
 * (160 x 120) from the same read-out of the sensor until the white
 * balance of ARDUCAM_AWB_AUTO stands still, and then returns to the
 * format and size that were set up. From then on JPEG pictures use the
 * gains it found, fixed, in place of the sensor's own white balance. Call
 * it again when the light or the size of the pictures has changed: the
 * gains differ between sizes up to 400 wide, up to 800 wide and above.
 * No pictures can be taken while it runs; it took 3.2 to 5.3 s on the
 * board for 320 x 240, 640 x 480 and 800 x 600. A white wall then measured
 * R 149, G 146, B 146 in a 640 x 480 JPEG; with gains found on small
 * pictures of the other read-out it had measured R 145, G 149, B 130.
 *
 * False if the limits do not say ARDUCAM_AWB_AUTO, if the sensor did not
 * answer, or if the white balance did not stand still within timeout_ms,
 * for example because nothing white is in view; JPEG then stays as it was
 * before the call.
 */
bool arducam_calibrate_wb(arducam_t *cam, uint32_t timeout_ms);

/* What the sensor's control has arrived at. */
typedef struct {
    uint16_t gain_x16;      /* the gain in use, times 16: 16 means 1 */
    uint16_t exposure;      /* the exposure in use, in lines of the sensor */
    uint8_t luma;           /* mean brightness as the sensor measures it, 0 to 255 */
    uint8_t clock_div;      /* what the sensor's clock is divided by: 1, 2 or 4 */
    uint8_t wb_r, wb_b;     /* with ARDUCAM_AWB_AUTO, in YUYV or in JPEG after
                               arducam_calibrate_wb(): the red and blue gains the driver has
                               arrived at, 64 is 1.0; else 0 */
    uint8_t wb_state;       /* then: 0 searching, 1 balanced, 2 holding the gains because
                               too little white is in view */
    uint8_t denoise;        /* 1: pictures are being filtered (`denoise`) */
    uint8_t flickers;       /* with ARDUCAM_AE_FLICKERS: the whole flickers the exposure
                               lasts, 0 below one; else 0 */
    uint16_t frame_lines;   /* lines of one frame of the sensor, with those `mains` added */
    uint16_t flicker_x16;   /* with `mains` 50 or 60: the sensor's lines in one flicker at
                               the clock in use, times 16; else 0. An exposure of a whole
                               number of flickers is a multiple of this / 16 */
    uint16_t line_hz;       /* the line rate in use (see arducam_tune_t) */
} arducam_status_t;

/* Read them. A gain at gain_max means the scene is too dark for the
 * limits: raise `slow` or add light. In room light the exposure stood at
 * its longest, 335 lines for pictures up to 400 wide and 671 above.
 * With `mains` 50 or 60 the longest is frame_lines - 1; if the exposure
 * stays below that in dim light, at a value that is no whole number of
 * flickers, the sensor's own control does not use the longer frame: use
 * ARDUCAM_AE_FLICKERS. False if the sensor did not answer. */
bool arducam_get_status(arducam_t *cam, arducam_status_t *status);

/*
 * Measure how many lines the sensor reads in a second, for `line_hz` of
 * arducam_tune_t: it counts the starts of pictures for `ms` milliseconds
 * (1000 to 16000; longer is more exact) and multiplies by the lines of a
 * frame. The result is for the undivided clock, whatever `slow` is, and
 * for the pictures that are set up. The calling task is busy for that
 * time and no picture can be taken. Returns -1 if no pictures are set
 * up, the bus failed or the sensor sent too few pictures.
 */
int32_t arducam_measure_line_rate(arducam_t *cam, uint32_t ms);

/*
 * Replace the picture by eight vertical colour bars made in the sensor,
 * or return to the real picture. Call it after arducam_set_mode().
 * The sensor lays the bars over the picture, and bright parts of the
 * scene show through them, so the bytes are not the same in every
 * picture. The bars change every data line between neighbouring bytes,
 * which makes them a hard test of the path from the sensor to the FIFO.
 */
bool arducam_test_pattern(arducam_t *cam, bool on);

/*
 * Take one picture into the FIFO and wait until it is complete. *bytes
 * (NULL is allowed) gets its length: width * height * 2 for YUYV. A JPEG
 * can have a few filling bytes after its end mark (FF D9), which are
 * part of the length. False if the ArduChip did not report a complete
 * picture within timeout_ms, or if the picture is empty.
 */
bool arducam_capture(arducam_t *cam, uint32_t timeout_ms, uint32_t *bytes);

/*
 * The two halves of arducam_capture(), for a caller that has other work
 * while the sensor makes the picture, such as sending the picture before.
 *
 * arducam_capture_start() tells the ArduChip to store the sensor's next
 * picture and returns at once. The picture that was in the FIFO is gone
 * from then on, so read it before, to its end if the white balance is
 * the board's or `denoise` is on. arducam_capture_wait() waits until the
 * picture is complete and gives its length, as arducam_capture() does.
 *
 *     arducam_capture_start(cam);
 *     ...                                      // up to here: other work
 *     if (arducam_capture_wait(cam, 1000, &bytes)) {
 *         arducam_fifo_read(cam, buf, n);
 *     }
 *
 * Both return false as arducam_capture() does; arducam_capture_wait() also
 * if no picture was started, or if arducam_set_mode() was called since.
 * A picture that was started and is never waited for does no harm.
 */
bool arducam_capture_start(arducam_t *cam);
bool arducam_capture_wait(arducam_t *cam, uint32_t timeout_ms, uint32_t *bytes);

/*
 * The next `len` bytes of the picture in the FIFO. Each call continues
 * where the one before ended. A buffer that starts at an address
 * divisible by 4, with a length divisible by 4, is read without a copy.
 * False if the bus call failed. Reading more than the picture holds is
 * not an error and gives bytes without meaning. With `denoise` the bytes
 * are the filtered ones, and the pictures must be read in the order in
 * which they were taken.
 */
bool arducam_fifo_read(arducam_t *cam, uint8_t *buf, size_t len);

/* Start reading the picture in the FIFO from its first byte again. With
 * `denoise` the bytes that were read before come out as they did then. */
bool arducam_fifo_rewind(arducam_t *cam);

#ifdef __cplusplus
}
#endif
