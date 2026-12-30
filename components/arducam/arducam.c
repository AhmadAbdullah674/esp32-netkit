/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * arducam - the Arducam Mini 2MP Plus on ESP-IDF's SPI and I2C drivers.
 *
 * SPI, as the ArduChip expects it: chip select low, one command byte,
 * then data. The command is a register number, with bit 7 set for a
 * write. Command 0x3C reads the FIFO for as long as chip select stays
 * low.
 *
 * I2C: the OV2640 speaks SCCB, which is I2C with one-byte register
 * numbers. A read is sent as two messages, register number and then the
 * value, with a stop between them, as SCCB defines it.
 *
 * What the board taught (DevKit V1, ArduChip revision 0x73, OV2640
 * version 0x42, December 2026). The details are at the places named.
 *
 * - The OV2640 sends no pictures after a reset. A capture then never
 *   completes. It has to be set up first: arducam_set_mode().
 * - SPI is not where pictures go wrong. One stored picture of 38400
 *   bytes read at 8, 8, 4 and 1 MHz was the same every time. A FIFO read
 *   has no filling byte at its start, and the next read goes on where
 *   the last one ended, also after chip select was high in between.
 * - The ArduChip's timing register must be 0x00 with this set-up, not
 *   the 0x02 of Arducam's own example: see TIMING_VSYNC.
 * - The ArduChip reports 8 bytes more than a picture has: see FIFO_EXTRA.
 * - Uncompressed pictures arrive with wrong top bits when the sensor
 *   sends them too fast. That limits their size and rate: see YUYV_CLOCK.
 * - The sensor stops taking register writes when its own clock is
 *   divided by 8 (CLKRC 0x07): see YUYV_CLOCK.
 * - In dim light pictures show thin horizontal lines with a blue or
 *   yellow tint, different ones in every picture. Each is a whole row
 *   shifted by a few counts: the sensor's row noise, which its gain
 *   amplifies. In a clip of 118 pictures there were 13 such rows a
 *   picture at a mean brightness of 122 and 42 at 92. Not a fault of the
 *   buses. A slower sensor clock removes most of them: see apply_tune().
 */
#include "arducam.h"
#include "cam3a.h"
#include "tnr.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "osal.h"
#include "sdkconfig.h"

/* The OV2640's tables of register values are read from Espressif's
 * esp32-camera in third_party/ (the version is pinned in setup.sh); none
 * of its code is built. Its tables ask for a place in RAM, which is
 * switched off here, so they stay in flash. This is the last include,
 * because its short register names (TEST, RESET, GAIN) must not reach
 * other headers. */
#include "esp_attr.h"
#undef DRAM_ATTR
#define DRAM_ATTR
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-const-variable"
#include "ov2640_settings.h"
#pragma GCC diagnostic pop

#define TABLE_LEN(t)        ((int)(sizeof(t) / sizeof((t)[0])))
/* A table of esp32-camera, without the { 0, 0 } that ends it. */
#define ESP_TABLE_LEN(t)    (TABLE_LEN(t) - 1)

/* The most bytes in one SPI transfer. A longer FIFO read is sent as
 * several transfers with chip select held low. */
#define SPI_CHUNK           4096

/* Transfers up to this size wait for their end without an interrupt. */
#define SPI_POLL_MAX        64

/* How long one I2C message may take. */
#define I2C_TIMEOUT_MS      100

#define CMD_WRITE           0x80
#define CMD_FIFO_BURST      0x3C

#define FIFO_CLEAR          0x01
#define FIFO_START          0x02
#define FIFO_REWIND         0x10
#define STATUS_VSYNC        0x01
#define STATUS_DONE         0x08
#define FIFO_BYTES          0x800000u       /* 8 MB */

/* OV2640 registers used here. */
#define OV_BANK_SELECT      0xFF
#define OV_COM7             0x12            /* sensor bank; bit 7 resets, bit 1 colour bars */
#define OV_COM7_RESET       0x80
#define OV_COM7_BARS        0x02
#define OV_CLKRC            0x11            /* sensor bank; divides the sensor's clock */
#define OV_R_BYPASS         0x05            /* DSP bank; 1 takes the DSP out of the path */
#define OV_R_DVP_SP         0xD3            /* DSP bank; divides the pixel clock */
#define OV_GAIN             0x00            /* sensor bank; the gain in use */
#define OV_REG04            0x04            /* sensor bank; bits 1:0 are the lowest of the exposure */
#define OV_AEC              0x10            /* sensor bank; bits 9:2 of the exposure */
#define OV_COM9             0x14            /* sensor bank; bits 7:5 are the highest gain allowed */
#define OV_YAVG             0x2F            /* sensor bank; mean brightness as the sensor sees it */
#define OV_REG45            0x45            /* sensor bank; bits 5:0 are bits 15:10 of the exposure */
#define OV_AWB_CTRL         0xC7            /* DSP bank; bit 6 takes the colour gains from 0xCC to 0xCE */
#define OV_AWB_MANUAL       0x40
#define OV_AWB_R            0xCC            /* DSP bank; red, green and blue gain, 0x40 is about 1.0 */
#define OV_AWB_G            0xCD
#define OV_AWB_B            0xCE
#define OV_COM3             0x0C            /* sensor bank; which lamp flicker the exposure avoids */
#define OV_COM3_AUTO        0x3A            /* the sensor finds out by itself whether 50 or 60 Hz */
#define OV_COM3_60HZ        0x38            /* 60 Hz, and the sensor does not look for itself */
#define OV_COM3_50HZ        0x3C
#define OV_COM8             0x13            /* sensor bank; bit 0: the sensor sets the exposure itself */
#define OV_COM8_AEC         0x01
#define OV_FLL              0x46            /* sensor bank; lines added to every frame, low 8 bits */
#define OV_FLH              0x47            /* and the high 8 bits */
#define OV_COM25            0x4E            /* sensor bank; bits 7:6 and 5:4 are bits 9:8 of BD50 and BD60 */
#define OV_BD50             0x4F            /* sensor bank; lines of the sensor in 1/100 s */
#define OV_BD60             0x50            /* sensor bank; lines in 1/120 s */
#define OV_BD_STEPS         0x5A            /* sensor bank; most steps of BD50 (high half) and BD60, each minus one */
#define OV_AEW              0x24            /* sensor bank; the exposure falls when the brightness is above this */
#define OV_AEB              0x25            /* sensor bank; and rises when it is below this */
#define OV_VV               0x26            /* sensor bank; beyond these two limits it moves in large steps */

/*
 * How fast the sensor sends its bytes to the ArduChip.
 *
 * Found on the board (ArduChip revision 0x73): when the pixel clock is
 * faster than an eighth of the sensor's clock, the ArduChip takes the top
 * bit (D7) of some bytes from the byte before. With the pixel divider on
 * "automatic" (bit 7 of R_DVP_SP), 0.35 % of the bytes of a 160 x 120
 * picture of colour bars were wrong and 4 % at 640 x 480. A larger
 * picture has more bytes in each line, so its pixel clock can only be
 * slow enough if the whole sensor runs slower, which costs pictures a
 * second. Neither the sensor's other clock edge (COM10 bit 4) nor its
 * output drive (COM2) removed the errors.
 *
 * Each row was counted on six pictures of colour bars without a wrong
 * top bit; the rates were measured in the same run. clkrc is the divider
 * of the sensor's clock minus one. JPEG is not in the table: its bytes
 * are few, and the pixel divider of 8 it has always used is slow enough.
 *
 * What else was tried at 320 x 240, as single wrong bytes in six pictures:
 * automatic 19000 to 23000; pixel divider 4 at the full clock 5200 to
 * 7300; pixel divider 6 or more at the full clock gave no picture at
 * all, because the bytes of a line no longer fit into its time. For
 * 800 x 600 no values were found that give both a picture and no errors.
 *
 * Do not divide the sensor's clock by 8 (clkrc 0x07). In two runs the
 * sensor then took no more register writes at 400 kHz, although it still
 * answered to its address, and an ESP32 reset did not help, because the
 * sensor keeps the value. A later reset over I2C worked; why is not
 * known. Its I2C logic runs on the divided clock.
 */
typedef struct {
    int max_width;          /* for pictures up to this width */
    uint8_t clkrc;          /* OV_CLKRC */
    uint8_t dvp_sp;         /* OV_R_DVP_SP */
} yuyv_clock_t;

static const yuyv_clock_t YUYV_CLOCK[] = {
    { 160, 0x00, 0x08 },    /* 160 x 120: 63 pictures a second */
    { 320, 0x01, 0x04 },    /* 320 x 240: 31 */
    { 640, 0x03, 0x02 },    /* 640 x 480: 8 */
};
#define YUYV_MAX_WIDTH      640

/* JPEG: the sensor's clock is not divided. */
#define JPEG_CLKRC          0x00

/* The largest divider of the sensor's clock that is used: see above for
 * what happened at 8. */
#define CLOCK_DIV_MAX       4

/* The ArduChip's timing register. Bit 1 is the level of VSYNC and bit 3
 * the edge of the pixel clock. Found on the board (ArduChip revision
 * 0x73): with bit 1 set, the chip stores the gap between two pictures
 * instead of the picture; with bit 3 set, YUYV arrives one byte late. */
#define TIMING_VSYNC        0x00

/* The ArduChip counts this many bytes more than the picture has, and
 * hands them out after it. Found on the board: a 160 x 120 YUYV picture
 * is reported as 38408 bytes. */
#define FIFO_EXTRA          8
#define OV_MIDH             0x1C
#define OV_MIDL             0x1D
#define OV_PIDH             0x0A
#define OV_PIDL             0x0B

#if CONFIG_IDF_TARGET_ESP32
#define CAM_SPI_HOST        SPI3_HOST       /* VSPI: 18, 19, 23 and 5 are its own pins */
#else
#define CAM_SPI_HOST        SPI2_HOST
#endif

struct arducam {
    arducam_config_t cfg;
    i2c_master_bus_handle_t i2c_bus;
    i2c_master_dev_handle_t i2c_dev;
    spi_device_handle_t spi_dev;
    bool spi_bus_up;
    uint32_t spi_hz;
    int spi_mode;
    int bank;               /* the selected register set, -1 if not known */
    arducam_tune_t tune;    /* written again after every arducam_set_mode() */
    bool mode_set;          /* the sensor has been set up */
    bool yuyv;              /* the format it was set up for */
    uint8_t base_div;       /* divider of the sensor's clock that the size needs */
    uint8_t base_pclk;      /* pixel clock divider that goes with it */
    uint8_t clock_div;      /* divider in use */
    uint16_t width, height; /* of the pictures that were set up */
    uint16_t lines;         /* lines the sensor reads for one picture, with the blank ones */
    uint8_t bd50, bd60;     /* lines in 1/100 s and 1/120 s at the undivided clock */
    uint8_t readout;        /* which of the sensor's three read-outs: an index for LINE_HZ */
    uint16_t frame_lines;   /* `lines` and those that `mains` added */
    uint16_t flicker_x16;   /* with `mains`: lines in one flicker at the clock in use, times 16 */
    uint16_t line_hz;       /* the line rate the flicker values were worked out from */
    bool mains_regs;        /* `mains` has written frame and flicker registers since the set-up */
    bool wb_on;             /* the driver balances the colours: see apply_tune() */
    bool wb_cal;            /* arducam_calibrate_wb() found gains: JPEG uses them */
    bool wb_skip;           /* the picture in the FIFO is not used for the white balance */
    uint8_t wb_skipped;     /* pictures in a row for which that was so */
    uint32_t light;         /* gain times exposure at the last picture: see sensor_follow() */
    bool started;           /* arducam_capture_start() ran and its picture was not waited for yet */
    bool tune_given;        /* arducam_set_tune() was called: no default replaces the limits */
    cam3a_t wb;
    bool ae_on;             /* the driver sets the exposure (ARDUCAM_AE_FLICKERS) */
    cam3a_ae_t ae;
    uint8_t reg04, reg45;   /* these two hold other bits beside the exposure's */
    bool calibrating;       /* arducam_calibrate_wb() is taking its pictures */
    bool tnr_on;            /* pictures are filtered as they are read (`denoise`) */
    tnr_t tnr;
    uint8_t *tnr_mem;       /* the last picture, for the filter */
    uint32_t tnr_bytes;
    uint8_t test_and;       /* all answers of the last chip check, ANDed */
    uint8_t test_or;        /* and ORed */
};

static char s_error[112] = "";

static void set_error(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_error, sizeof(s_error), fmt, ap);
    va_end(ap);
}

const char *arducam_last_error(void)
{
    return s_error;
}

/* ---- SPI ---------------------------------------------------------------- */

static bool spi_attach(arducam_t *cam, uint32_t hz, int mode)
{
    spi_device_interface_config_t dev = {
        .command_bits = 8,
        .mode = (uint8_t)mode,
        .clock_speed_hz = (int)hz,
        .spics_io_num = cam->cfg.pin_cs,
        .queue_size = 1,
    };
    spi_device_handle_t handle;
    esp_err_t err = spi_bus_add_device(CAM_SPI_HOST, &dev, &handle);
    if (err != ESP_OK) {
        set_error("SPI: %u Hz in mode %d was not accepted (%s)", (unsigned)hz, mode, esp_err_to_name(err));
        return false;
    }
    cam->spi_dev = handle;
    cam->spi_hz = hz;
    cam->spi_mode = mode;
    return true;
}

bool arducam_spi_set(arducam_t *cam, uint32_t hz, int mode)
{
    if (hz == 0 || mode < 0 || mode > 3) {
        set_error("SPI: the clock must be above 0 and the mode 0 to 3");
        return false;
    }
    uint32_t old_hz = cam->spi_hz;
    int old_mode = cam->spi_mode;
    if (cam->spi_dev != NULL) {
        spi_bus_remove_device(cam->spi_dev);
        cam->spi_dev = NULL;
    }
    if (spi_attach(cam, hz, mode)) {
        return true;
    }
    /* Back to what worked before; the error text stays. */
    char keep[sizeof(s_error)];
    memcpy(keep, s_error, sizeof(keep));
    spi_attach(cam, old_hz, old_mode);
    memcpy(s_error, keep, sizeof(s_error));
    return false;
}

uint32_t arducam_spi_hz(arducam_t *cam)
{
    int khz = 0;
    if (cam->spi_dev == NULL || spi_device_get_actual_freq(cam->spi_dev, &khz) != ESP_OK) {
        return 0;
    }
    return (uint32_t)khz * 1000u;
}

/* One command byte and one data byte. For a read, *value gets the answer. */
static bool chip_xfer(arducam_t *cam, uint8_t cmd, uint8_t out, uint8_t *value)
{
    if (cam->spi_dev == NULL) {
        set_error("SPI: not set up");
        return false;
    }
    spi_transaction_t t = {
        .flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA,
        .cmd = cmd,
        .length = 8,
        .tx_data = { out },
    };
    esp_err_t err = spi_device_polling_transmit(cam->spi_dev, &t);
    if (err != ESP_OK) {
        set_error("SPI: transfer failed (%s)", esp_err_to_name(err));
        return false;
    }
    if (value != NULL) {
        *value = t.rx_data[0];
    }
    return true;
}

bool arducam_chip_read(arducam_t *cam, uint8_t reg, uint8_t *value)
{
    return chip_xfer(cam, reg & (uint8_t)~CMD_WRITE, 0x00, value);
}

bool arducam_chip_write(arducam_t *cam, uint8_t reg, uint8_t value)
{
    return chip_xfer(cam, reg | CMD_WRITE, value, NULL);
}

/* The bytes come as the ArduChip stored them. Checked on the board: no
 * filling byte before the first one, and a new read (chip select high in
 * between) continues with the next byte of the picture. */
bool arducam_fifo_read(arducam_t *cam, uint8_t *buf, size_t len)
{
    uint8_t *picture = buf;
    size_t all = len;
    if (len == 0) {
        return true;
    }
    if (cam->spi_dev == NULL) {
        set_error("SPI: not set up");
        return false;
    }
    /* Chip select can only be held between transfers while the bus is ours. */
    esp_err_t err = spi_device_acquire_bus(cam->spi_dev, portMAX_DELAY);
    if (err != ESP_OK) {
        set_error("SPI: bus not free (%s)", esp_err_to_name(err));
        return false;
    }
    bool first = true;
    while (len > 0 && err == ESP_OK) {
        size_t n = len < SPI_CHUNK ? len : SPI_CHUNK;
        spi_transaction_ext_t t = {
            .base = {
                .flags = SPI_TRANS_VARIABLE_CMD | (len > n ? SPI_TRANS_CS_KEEP_ACTIVE : 0),
                .cmd = CMD_FIFO_BURST,
                .length = n * 8,
                .rxlength = n * 8,
                .rx_buffer = buf,
            },
            /* Only the first transfer of a read carries the command. */
            .command_bits = first ? 8 : 0,
        };
        if (n <= SPI_POLL_MAX) {
            err = spi_device_polling_transmit(cam->spi_dev, &t.base);
        } else {
            err = spi_device_transmit(cam->spi_dev, &t.base);
        }
        first = false;
        buf += n;
        len -= n;
    }
    spi_device_release_bus(cam->spi_dev);
    if (err != ESP_OK) {
        set_error("SPI: reading the FIFO failed (%s)", esp_err_to_name(err));
        return false;
    }
    if (cam->wb_on) {
        /* Every byte of a picture passes here, whoever reads it. */
        cam3a_feed(&cam->wb, picture, all);
    }
    if (cam->tnr_on) {
        /* After the white balance has seen the bytes as the sensor sent them. */
        tnr_feed(&cam->tnr, picture, all);
    }
    return true;
}

bool arducam_fifo_rewind(arducam_t *cam)
{
    if (cam->wb_on && !cam->wb_skip) {
        cam3a_begin(&cam->wb, cam->width, cam->height);     /* the picture comes again */
    }
    if (cam->tnr_on) {
        tnr_rewind(&cam->tnr);
    }
    return arducam_chip_write(cam, ARDUCAM_REG_FIFO, FIFO_REWIND);
}

/* ---- I2C ---------------------------------------------------------------- */

static bool i2c_attach(arducam_t *cam, uint32_t hz)
{
    i2c_device_config_t dev = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = ARDUCAM_SENSOR_ADDR,
        .scl_speed_hz = hz,
    };
    i2c_master_dev_handle_t handle;
    esp_err_t err = i2c_master_bus_add_device(cam->i2c_bus, &dev, &handle);
    if (err != ESP_OK) {
        set_error("I2C: %u Hz was not accepted (%s)", (unsigned)hz, esp_err_to_name(err));
        return false;
    }
    cam->i2c_dev = handle;
    cam->cfg.i2c_hz = hz;
    return true;
}

bool arducam_i2c_set(arducam_t *cam, uint32_t hz)
{
    if (hz == 0) {
        set_error("I2C: the clock must be above 0");
        return false;
    }
    uint32_t old_hz = cam->cfg.i2c_hz;
    if (cam->i2c_dev != NULL) {
        i2c_master_bus_rm_device(cam->i2c_dev);
        cam->i2c_dev = NULL;
    }
    if (i2c_attach(cam, hz)) {
        return true;
    }
    char keep[sizeof(s_error)];
    memcpy(keep, s_error, sizeof(keep));
    i2c_attach(cam, old_hz);
    memcpy(s_error, keep, sizeof(s_error));
    return false;
}

int arducam_i2c_scan(arducam_t *cam, uint8_t *found, int max)
{
    int count = 0;
    for (int addr = 0x08; addr <= 0x77; addr++) {
        esp_err_t err = i2c_master_probe(cam->i2c_bus, (uint16_t)addr, 20);
        if (err == ESP_OK) {
            if (found != NULL && count < max) {
                found[count] = (uint8_t)addr;
            }
            count++;
        } else if (err != ESP_ERR_NOT_FOUND) {
            set_error("I2C: the bus does not work (%s): a line is held low, or SDA and SCL have no pull-ups",
                      esp_err_to_name(err));
            return -1;
        }
    }
    return count;
}

static bool sensor_raw_write(arducam_t *cam, uint8_t reg, uint8_t value)
{
    uint8_t msg[2] = { reg, value };
    esp_err_t err = i2c_master_transmit(cam->i2c_dev, msg, sizeof(msg), I2C_TIMEOUT_MS);
    if (err != ESP_OK) {
        cam->bank = -1;
        set_error("I2C: the sensor did not take register 0x%02X (%s)", reg, esp_err_to_name(err));
        return false;
    }
    return true;
}

static bool sensor_bank(arducam_t *cam, int bank)
{
    if (bank != ARDUCAM_BANK_DSP && bank != ARDUCAM_BANK_SENSOR) {
        set_error("I2C: there is no register set %d", bank);
        return false;
    }
    if (cam->i2c_dev == NULL) {
        set_error("I2C: not set up");
        return false;
    }
    if (cam->bank == bank) {
        return true;
    }
    if (!sensor_raw_write(cam, OV_BANK_SELECT, (uint8_t)bank)) {
        return false;
    }
    cam->bank = bank;
    return true;
}

bool arducam_sensor_write(arducam_t *cam, int bank, uint8_t reg, uint8_t value)
{
    if (!sensor_bank(cam, bank) || !sensor_raw_write(cam, reg, value)) {
        return false;
    }
    if (reg == OV_BANK_SELECT) {
        cam->bank = -1;         /* the caller changed the bank: select it again for the next call */
    }
    return true;
}

bool arducam_sensor_read(arducam_t *cam, int bank, uint8_t reg, uint8_t *value)
{
    if (!sensor_bank(cam, bank)) {
        return false;
    }
    esp_err_t err = i2c_master_transmit(cam->i2c_dev, &reg, 1, I2C_TIMEOUT_MS);
    if (err == ESP_OK) {
        err = i2c_master_receive(cam->i2c_dev, value, 1, I2C_TIMEOUT_MS);
    }
    if (err != ESP_OK) {
        cam->bank = -1;
        set_error("I2C: the sensor did not give register 0x%02X (%s)", reg, esp_err_to_name(err));
        return false;
    }
    return true;
}

/* ---- Open and close ----------------------------------------------------- */

arducam_t *arducam_open(const arducam_config_t *config)
{
    if (config == NULL) {
        set_error("no configuration given");
        return NULL;
    }
    arducam_t *cam = calloc(1, sizeof(*cam));
    if (cam == NULL) {
        set_error("out of memory");
        return NULL;
    }
    cam->cfg = *config;
    cam->bank = -1;
    cam->tune = (arducam_tune_t)ARDUCAM_TUNE_DEFAULT;
    cam3a_init(&cam->wb, NULL);
    if (cam->cfg.spi_hz == 0) {
        cam->cfg.spi_hz = ARDUCAM_SPI_DEFAULT_HZ;
    }
    if (cam->cfg.i2c_hz == 0) {
        cam->cfg.i2c_hz = ARDUCAM_I2C_DEFAULT_HZ;
    }

    i2c_master_bus_config_t i2c = {
        /* A fixed port, so that a second open fails here and does not take
         * the other port on the same pins. */
        .i2c_port = I2C_NUM_0,
        .sda_io_num = cam->cfg.pin_sda,
        .scl_io_num = cam->cfg.pin_scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        /* Weak, about 45 kOhm. They help a board whose own pull-ups are
         * missing to answer at 100 kHz, and do no harm otherwise. */
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&i2c, &cam->i2c_bus);
    if (err != ESP_OK) {
        cam->i2c_bus = NULL;
        set_error("I2C: SDA %d and SCL %d cannot be used (%s)",
                  cam->cfg.pin_sda, cam->cfg.pin_scl, esp_err_to_name(err));
        arducam_close(cam);
        return NULL;
    }
    if (!i2c_attach(cam, cam->cfg.i2c_hz)) {
        arducam_close(cam);
        return NULL;
    }

    spi_bus_config_t spi = {
        .mosi_io_num = cam->cfg.pin_mosi,
        .miso_io_num = cam->cfg.pin_miso,
        .sclk_io_num = cam->cfg.pin_sck,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = SPI_CHUNK,
    };
    err = spi_bus_initialize(CAM_SPI_HOST, &spi, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        set_error("SPI: MOSI %d, MISO %d and SCK %d cannot be used (%s)",
                  cam->cfg.pin_mosi, cam->cfg.pin_miso, cam->cfg.pin_sck, esp_err_to_name(err));
        arducam_close(cam);
        return NULL;
    }
    cam->spi_bus_up = true;
    if (!spi_attach(cam, cam->cfg.spi_hz, 0)) {
        arducam_close(cam);
        return NULL;
    }
    return cam;
}

void arducam_close(arducam_t *cam)
{
    if (cam == NULL) {
        return;
    }
    if (cam->spi_dev != NULL) {
        spi_bus_remove_device(cam->spi_dev);
    }
    if (cam->spi_bus_up) {
        spi_bus_free(CAM_SPI_HOST);
    }
    if (cam->i2c_dev != NULL) {
        i2c_master_bus_rm_device(cam->i2c_dev);
    }
    if (cam->i2c_bus != NULL) {
        i2c_del_master_bus(cam->i2c_bus);
    }
    free(cam->tnr_mem);
    free(cam);
}

/* ---- Checks ------------------------------------------------------------- */

int arducam_chip_errors(arducam_t *cam, int rounds)
{
    int errors = 0;
    cam->test_and = 0xFF;
    cam->test_or = 0x00;
    for (int i = 0; i < rounds; i++) {
        /* 0x55 and 0xAA first, then values that change every bit. */
        uint8_t want = i == 0 ? 0x55 : i == 1 ? 0xAA : (uint8_t)(i * 37 + 1);
        uint8_t got = 0;
        if (!arducam_chip_write(cam, ARDUCAM_REG_TEST, want) ||
            !arducam_chip_read(cam, ARDUCAM_REG_TEST, &got)) {
            return -1;
        }
        cam->test_and &= got;
        cam->test_or |= got;
        if (got != want) {
            errors++;
        }
    }
    return errors;
}

bool arducam_check_chip(arducam_t *cam, int rounds)
{
    int errors = arducam_chip_errors(cam, rounds);
    if (errors < 0) {
        return false;
    }
    if (errors == 0) {
        return true;
    }
    if (cam->test_or == 0x00) {
        set_error("SPI: every answer is 0x00: check the camera's power, then MISO, SCK and CS");
    } else if (cam->test_and == 0xFF) {
        set_error("SPI: every answer is 0xFF: check MISO, SCK and CS");
    } else {
        set_error("SPI: %d of %d answers wrong at %u Hz: MOSI or MISO swapped, wires too long, or clock too fast",
                  errors, rounds, (unsigned)cam->spi_hz);
    }
    return false;
}

bool arducam_sensor_id(arducam_t *cam, arducam_id_t *id)
{
    uint8_t midh, midl, pidh, pidl;
    if (!arducam_sensor_read(cam, ARDUCAM_BANK_SENSOR, OV_MIDH, &midh) ||
        !arducam_sensor_read(cam, ARDUCAM_BANK_SENSOR, OV_MIDL, &midl) ||
        !arducam_sensor_read(cam, ARDUCAM_BANK_SENSOR, OV_PIDH, &pidh) ||
        !arducam_sensor_read(cam, ARDUCAM_BANK_SENSOR, OV_PIDL, &pidl)) {
        return false;
    }
    id->maker = (uint16_t)(midh << 8 | midl);
    id->product = pidh;
    id->version = pidl;
    if (pidh != 0x26) {
        set_error("the sensor answers but is not an OV2640 (maker 0x%04X, product 0x%02X%02X)",
                  id->maker, pidh, pidl);
        return false;
    }
    return true;
}

bool arducam_reset(arducam_t *cam)
{
    if (!arducam_chip_write(cam, ARDUCAM_REG_RESET, 0x80)) {
        return false;
    }
    osal_sleep_ms(100);
    if (!arducam_chip_write(cam, ARDUCAM_REG_RESET, 0x00)) {
        return false;
    }
    osal_sleep_ms(100);
    cam->bank = -1;
    if (!arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_COM7, OV_COM7_RESET)) {
        return false;
    }
    /* The reset also returns the bank register to its default. */
    cam->bank = -1;
    osal_sleep_ms(100);
    return true;
}

int arducam_vsync_count(arducam_t *cam, uint32_t ms)
{
    int count = 0;
    bool was_high = true;       /* a level that is high from the start is not counted */
    uint64_t end = osal_time_ms() + ms;
    while (osal_time_ms() < end) {
        uint8_t status;
        if (!arducam_chip_read(cam, ARDUCAM_REG_STATUS, &status)) {
            return -1;
        }
        bool high = (status & STATUS_VSYNC) != 0;
        if (high && !was_high) {
            count++;
        }
        was_high = high;
    }
    return count;
}

/* One stretch of counting, and the most stretches of one measurement. */
#define RATE_STRETCH_MS     1000
#define RATE_STRETCHES      16

int32_t arducam_measure_line_rate(arducam_t *cam, uint32_t ms)
{
    uint32_t rate[RATE_STRETCHES];      /* pictures in 1000 s, one figure for each stretch */
    int stretches = 0;
    if (!cam->mode_set) {
        set_error("line rate: no pictures are set up");
        return -1;
    }
    /* Each stretch is timed from its first start of a picture to its
     * last, so it does not matter where in a frame it begins. The middle
     * one of the stretches' figures is used: a start that was missed,
     * because another task ran, spoils only its own stretch. Between
     * stretches the other tasks get their turn. */
    for (uint32_t done = 0; done + RATE_STRETCH_MS <= ms && stretches < RATE_STRETCHES; done += RATE_STRETCH_MS) {
        uint64_t end = osal_time_ms() + RATE_STRETCH_MS, first = 0, last = 0;
        uint32_t starts = 0;
        bool was_high = true;
        while (osal_time_ms() < end) {
            uint8_t status;
            if (!arducam_chip_read(cam, ARDUCAM_REG_STATUS, &status)) {
                return -1;
            }
            bool high = (status & STATUS_VSYNC) != 0;
            if (high && !was_high) {
                last = osal_time_ms();
                first = starts == 0 ? last : first;
                starts++;
            }
            was_high = high;
        }
        if (starts >= 3 && last > first) {
            uint32_t r = (uint32_t)((uint64_t)(starts - 1) * 1000000u / (last - first));
            int at = stretches++;
            for (; at > 0 && rate[at - 1] > r; at--) {
                rate[at] = rate[at - 1];        /* kept in order */
            }
            rate[at] = r;
        }
        osal_sleep_ms(20);
    }
    if (stretches == 0) {
        set_error("line rate: the sensor sent too few pictures in %u ms to measure", (unsigned)ms);
        return -1;
    }
    return (int32_t)((uint64_t)rate[stretches / 2] * cam->frame_lines * cam->clock_div / 1000u);
}

/* ---- Sensor set-up ------------------------------------------------------ */

static bool sensor_table(arducam_t *cam, const uint8_t (*table)[2], int len)
{
    for (int i = 0; i < len; i++) {
        if (!sensor_raw_write(cam, table[i][0], table[i][1])) {
            return false;
        }
        if (table[i][0] == OV_BANK_SELECT) {
            cam->bank = table[i][1];
        }
    }
    return true;
}

/* ---- Exposure, gain and white balance ----------------------------------- */

/* The value of COM9 bits 7:5 for a highest gain, or -1. */
static int gain_code(int gain_max)
{
    for (int code = 0; code < 7; code++) {
        if (gain_max == 2 << code) {
            return code;
        }
    }
    return -1;
}

/* The clock dividers for the size that was set up and the tune's `slow`.
 * For YUYV the two dividers always multiply to 8, which keeps the pixel
 * clock where no wrong bytes were counted (YUYV_CLOCK). */
static void tune_clock(arducam_t *cam, uint8_t *clkrc, uint8_t *pclk)
{
    int div = cam->base_div * cam->tune.slow;
    if (div > CLOCK_DIV_MAX) {
        div = cam->base_div > CLOCK_DIV_MAX ? cam->base_div : CLOCK_DIV_MAX;
    }
    cam->clock_div = (uint8_t)div;
    *clkrc = (uint8_t)(div - 1);
    *pclk = cam->yuyv ? (uint8_t)(8 / div) : cam->base_pclk;
}

/*
 * The sensor finds exposure, gain and white balance by itself; this only
 * sets its limits. The values for brightness and white balance are those
 * of esp32-camera.
 *
 * Found on the board, 160 x 120 in room light with Wi-Fi off, 12 pictures
 * of a still scene for each line. A row counts as tinted when its mean U
 * is 3 or more away from the same row's median over the pictures. The
 * exposure was at its longest (335 lines) every time, so the scene was
 * dim for this sensor.
 *
 *   slow  gain_max  gain used  mean Y  tinted rows a picture  sensor rate
 *    1       8        5.8       130         12.8                 63
 *    1       4        3.9       105         10.6                 63
 *    1       2        1.9        67          8.8                 63
 *    2       8        2.8       130          0.8                 31
 *    4       8        1.3       128          0.1                 16
 *
 * So the sensor's clock decides, far more than the gain: at half the clock
 * a line and with it the exposure last twice as long, and the rows are
 * gone at a gain that still showed 9 of them at the full clock. A lower
 * gain limit alone mostly makes the picture darker. Why the clock matters
 * that much is not known. At 320 x 240, whose clock is halved already,
 * 3.8 rows became 0.0 with slow 2 (6 pictures each).
 *
 * Colour bars at the new pairs of size and clock (160 x 120 at a half and
 * a quarter, 320 x 240 at a quarter) had no wrong top bit in 6 pictures
 * each. The exposure probably needs longer to settle at a slow clock:
 * JPEG of 640 x 480 at 8 pictures a second showed a brightness reading
 * of 29, against about 60 in the other runs, 3 s after
 * arducam_set_mode(). How long it needs was not measured.
 *
 * The sensor's flicker values (BD50, BD60) follow the clock: see below,
 * and apply_mains() for an exposure of whole flickers.
 */
/* The edges of the brightness the sensor's exposure control accepts
 * (AEW, AEB), for ae_level -2 to 2. Measured at 160 x 120 in one room: a
 * mean brightness of 99, 107, 117, 126 and 132 to 137. The middle one is
 * darker than esp32-camera's, which is the top one here: with a lamp in
 * view that one left 2 % of the pixels clipped and the user called the
 * picture over exposed. */
static const uint8_t AE_LEVEL[5][2] = {
    { 0x26, 0x20 }, { 0x2C, 0x26 }, { 0x32, 0x2C }, { 0x38, 0x32 }, { 0x3E, 0x38 },
};
#define AE_FAST             0x81            /* VV, as esp32-camera sets it */

/*
 * The lines the sensor reads in a second at its undivided clock, for its
 * three read-outs (pictures up to 400 wide, up to 800 wide, and above).
 * `mains` needs it, to know how many lines one flicker of the lamps lasts.
 * OmniVision's application notes give 60 pictures a second of 336 lines
 * and 30 of 672, which is 20160 lines, and 15 of 1248 for the largest
 * read-out. This board sent 63 a second where the notes say 60, and 31 to
 * 32 where they say 30 (counted to about one picture a second), so its
 * clock is taken as 5 % faster than the notes assume. The third figure is
 * the notes' with the same 5 % and was not measured. A measured figure
 * replaces these: `line_hz` of arducam_tune_t.
 */
static const uint16_t LINE_HZ[3] = { 21168, 21168, 19656 };
#define LINE_HZ_MIN         14000
#define LINE_HZ_MAX         27000

/* `mains` makes a frame longer by at most this share of its lines to fit
 * one more flicker in; where that does not suffice the frame stays. */
#define DUMMY_MAX_SHARE     8

/* The white balance leaves out a picture when gain times exposure differs
 * from the last picture's by more than this share: the brightness is
 * still moving then, and with it which pixels count as white. Never more
 * than WB_SKIP_MAX pictures in a row, so that a sensor whose values never
 * stand still cannot stop the white balance. */
#define LIGHT_MOVING_SHARE  8
#define WB_SKIP_MAX         4

/* The gain register as a gain times 16: each of the top four bits
 * doubles; the low four add sixteenths. */
static unsigned gain_x16(uint8_t reg)
{
    unsigned g = 16u + (reg & 0x0Fu);
    for (int bit = 4; bit < 8; bit++) {
        if ((reg >> bit) & 1) {
            g *= 2;
        }
    }
    return g;
}

static bool write_wb_gains(arducam_t *cam, const cam3a_gains_t *g, bool all)
{
    return arducam_sensor_write(cam, ARDUCAM_BANK_DSP, OV_AWB_R, g->r) &&
           (!all || arducam_sensor_write(cam, ARDUCAM_BANK_DSP, OV_AWB_G, g->g)) &&
           arducam_sensor_write(cam, ARDUCAM_BANK_DSP, OV_AWB_B, g->b);
}

/*
 * `mains` 50 or 60: the exposure is to last whole flickers of the lamps.
 * Written from the sensor's documents in December 2026 and not yet run on
 * a camera.
 *
 * The longest exposure is one line less than the frame, and the frame of
 * the smallest read-out (336 lines) is 3.8 flickers of a 60 Hz lamp at
 * half the clock, if the board's 63 pictures a second hold. The sensor
 * keeps to whole flickers only while the light suffices; in a dim room it
 * went to 335 lines, where up to 5 % of the lamp's swing stays in the
 * picture as soft moving bands (calculated). So the frame is made longer
 * by lines in which the sensor reads nothing (FLL, FLH), until the whole
 * number of flickers nearest to the frame fits with one line to spare: 18
 * lines for 4 flickers there, which costs 5 % of the pictures a second.
 * BD50 and BD60 get the lines of one flicker from the line rate and the
 * divided clock, and COM3 the mains frequency as given, because a sensor
 * that has guessed the other one keeps to the wrong multiple.
 *
 * Not known: whether the sensor's own exposure control uses the added
 * lines. OmniVision's notes say only that the longest exposure "is
 * changed" by them. arducam_get_status() shows it; ARDUCAM_AE_FLICKERS is
 * for the case that it does not.
 */
static bool apply_mains(arducam_t *cam)
{
    const arducam_tune_t *t = &cam->tune;
    uint32_t div = cam->clock_div, lines = cam->lines;
    /* Lines in one flicker at the clock in use, times 16. */
    uint32_t f50 = cam->line_hz * 16u / (100u * div), f60 = cam->line_hz * 16u / (120u * div);
    uint32_t flicker = t->mains == 50 ? f50 : f60;

    uint32_t count = (lines * 16u + flicker / 2u) / flicker;
    count = count > 0 ? count : 1;
    uint32_t frame = (count * flicker + 15u) / 16u + 1u;
    if (frame < lines || frame > lines + lines / DUMMY_MAX_SHARE) {
        frame = lines;
    }
    uint32_t dummy = frame - lines;
    uint32_t bd50 = (f50 + 8u) / 16u, bd60 = (f60 + 8u) / 16u;
    uint32_t steps50 = (frame - 1u) * 16u / f50, steps60 = (frame - 1u) * 16u / f60;
    steps50 = steps50 < 1 ? 1 : steps50 > 16 ? 16 : steps50;
    steps60 = steps60 < 1 ? 1 : steps60 > 16 ? 16 : steps60;

    uint8_t com25;
    cam->mains_regs = true;         /* also if a write below fails: `mains` 0 then undoes them */
    if (!arducam_sensor_read(cam, ARDUCAM_BANK_SENSOR, OV_COM25, &com25) ||
        !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_FLL, (uint8_t)dummy) ||
        !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_FLH, (uint8_t)(dummy >> 8)) ||
        !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_COM25,
                              (uint8_t)((com25 & 0x0F) | ((bd50 >> 8) & 3u) << 6 | ((bd60 >> 8) & 3u) << 4)) ||
        !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_BD50, (uint8_t)bd50) ||
        !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_BD60, (uint8_t)bd60) ||
        !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_BD_STEPS,
                              (uint8_t)(((steps50 - 1u) << 4) | (steps60 - 1u))) ||
        !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_COM3, t->mains == 50 ? OV_COM3_50HZ : OV_COM3_60HZ)) {
        return false;
    }
    cam->frame_lines = (uint16_t)frame;
    cam->flicker_x16 = (uint16_t)flicker;
    return true;
}

/* The exposure in lines. Registers 0x45 and 0x04 hold other bits too, and
 * the order is the application notes': highest bits first. */
static bool write_exposure(arducam_t *cam, unsigned lines)
{
    uint8_t reg45 = (uint8_t)((cam->reg45 & 0xC0) | ((lines >> 10) & 0x3F));
    uint8_t reg04 = (uint8_t)((cam->reg04 & 0xFC) | (lines & 0x03));
    if ((reg45 != cam->reg45 && !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_REG45, reg45)) ||
        !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_AEC, (uint8_t)(lines >> 2)) ||
        !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_REG04, reg04)) {
        return false;
    }
    cam->reg45 = reg45;
    cam->reg04 = reg04;
    return true;
}

/*
 * ARDUCAM_AE_FLICKERS: the sensor's own exposure control is switched off
 * (COM8 bit 0) and its gain control stays on; cam3a's rules choose the
 * exposure, one decision for each arducam_capture() (sensor_follow()).
 * Not yet run on a camera, and not known: whether the sensor's gain
 * control behaves when it runs alone.
 */
static bool apply_ae(arducam_t *cam)
{
    bool on = cam->tune.ae == ARDUCAM_AE_FLICKERS && cam->flicker_x16 != 0;
    uint8_t com8;
    if (!arducam_sensor_read(cam, ARDUCAM_BANK_SENSOR, OV_COM8, &com8)) {
        return false;
    }
    uint8_t want = on ? (uint8_t)(com8 & ~OV_COM8_AEC) : (uint8_t)(com8 | OV_COM8_AEC);
    if (want != com8 && !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_COM8, want)) {
        return false;
    }
    unsigned longest = cam->frame_lines - 1u;
    if (on && (!cam->ae_on || cam->ae.flicker_x16 != cam->flicker_x16 || cam->ae.max_lines != longest)) {
        /* A new start: the longest exposure of whole flickers. */
        cam3a_ae_init(&cam->ae, cam->flicker_x16, longest);
        if (!arducam_sensor_read(cam, ARDUCAM_BANK_SENSOR, OV_REG04, &cam->reg04) ||
            !arducam_sensor_read(cam, ARDUCAM_BANK_SENSOR, OV_REG45, &cam->reg45) ||
            !write_exposure(cam, cam->ae.lines)) {
            return false;
        }
    }
    cam->ae_on = on;
    return true;
}

/* `denoise`: the memory for the last picture is held only while pictures
 * are filtered. Without the memory the pictures pass as they are. */
static void apply_denoise(arducam_t *cam)
{
    uint32_t bytes = (uint32_t)cam->width * cam->height * 2u;
    bool want = cam->tune.denoise != 0 && cam->yuyv && !cam->calibrating && bytes <= ARDUCAM_DENOISE_MAX_BYTES;
    cam->tnr_on = false;
    if (want && (cam->tnr_mem == NULL || cam->tnr_bytes != bytes)) {
        free(cam->tnr_mem);
        cam->tnr_mem = malloc(bytes);
        cam->tnr_bytes = bytes;
    }
    if (!want || cam->tnr_mem == NULL) {
        free(cam->tnr_mem);
        cam->tnr_mem = NULL;
        return;
    }
    /* Also after a change of the limits: the next picture passes as it is. */
    tnr_init(&cam->tnr, cam->tnr_mem, cam->width, cam->height);
    cam->tnr_on = true;
}

static bool apply_sensor_tune(arducam_t *cam)
{
    const arducam_tune_t *t = &cam->tune;
    uint8_t com9, awb;
    if (!arducam_sensor_read(cam, ARDUCAM_BANK_SENSOR, OV_COM9, &com9) ||
        !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_COM9,
                              (uint8_t)((com9 & 0x1F) | (gain_code(t->gain_max) << 5))) ||
        !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_AEW, AE_LEVEL[t->ae_level + 2][0]) ||
        !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_AEB, AE_LEVEL[t->ae_level + 2][1]) ||
        !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_VV, AE_FAST)) {
        return false;
    }

    /* Lamps flicker at twice the mains frequency, and the exposure shows
     * no bands only if it lasts a whole number of flickers. The sensor
     * keeps to that if it knows how many of its lines one flicker lasts.
     * A divided clock makes every line longer, so the numbers of the
     * tables, which are for the undivided clock, are divided as well; this
     * is what OmniVision's application notes do for half the picture rate
     * (CA, A8 and 23 at 30 pictures a second, 65, 54 and 57 at 15). COM3
     * as in the same notes: the sensor finds out by itself whether the
     * lamps are on 50 or 60 Hz. */
    cam->line_hz = t->line_hz != 0 ? t->line_hz : LINE_HZ[cam->readout];
    if (cam->lines != 0 && t->mains != 0) {
        if (!apply_mains(cam)) {
            return false;
        }
    } else if (cam->lines != 0) {
        /* Back from `mains`: the frame gets its own length again. */
        uint8_t com25;
        if (cam->mains_regs &&
            (!arducam_sensor_read(cam, ARDUCAM_BANK_SENSOR, OV_COM25, &com25) ||
             !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_COM25, (uint8_t)(com25 & 0x0F)) ||
             !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_FLL, 0x00) ||
             !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_FLH, 0x00))) {
            return false;
        }
        cam->mains_regs = false;
        cam->frame_lines = cam->lines;
        cam->flicker_x16 = 0;
        int bd50 = cam->bd50 / cam->clock_div, bd60 = cam->bd60 / cam->clock_div;
        int steps50 = cam->lines / bd50, steps60 = cam->lines / bd60;
        steps50 = steps50 > 16 ? 16 : steps50;
        steps60 = steps60 > 16 ? 16 : steps60;
        if (!arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_BD50, (uint8_t)bd50) ||
            !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_BD60, (uint8_t)bd60) ||
            !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_BD_STEPS,
                                  (uint8_t)(((steps50 - 1) << 4) | (steps60 - 1))) ||
            !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_COM3, OV_COM3_AUTO)) {
            return false;
        }
    }

    /* White balance. The sensor's own takes the scene's average for grey;
     * with ARDUCAM_AWB_AUTO the driver does it instead wherever it sees
     * the pixels, by the gains that cam3a works out. */
    if (!arducam_sensor_read(cam, ARDUCAM_BANK_DSP, OV_AWB_CTRL, &awb)) {
        return false;
    }
    cam->wb_on = t->awb == ARDUCAM_AWB_AUTO && cam->yuyv;
    /* JPEG: the gains of arducam_calibrate_wb(), and only if it was called.
     * ARDUCAM_AWB_HOLD: the gains as they are, in both formats. */
    bool fixed = (t->awb == ARDUCAM_AWB_AUTO && !cam->yuyv && cam->wb_cal) || t->awb == ARDUCAM_AWB_HOLD;
    if (t->awb == ARDUCAM_AWB_SENSOR || (t->awb == ARDUCAM_AWB_AUTO && !cam->wb_on && !fixed)) {
        return arducam_sensor_write(cam, ARDUCAM_BANK_DSP, OV_AWB_CTRL, (uint8_t)(awb & ~OV_AWB_MANUAL));
    }
    cam3a_gains_t gains;
    if (cam->wb_on || fixed) {
        cam3a_get_gains(&cam->wb, &gains);
    } else {
        gains = (cam3a_gains_t){ wb_modes_regs[t->awb][0], wb_modes_regs[t->awb][1], wb_modes_regs[t->awb][2] };
    }
    return arducam_sensor_write(cam, ARDUCAM_BANK_DSP, OV_AWB_CTRL, (uint8_t)(awb | OV_AWB_MANUAL)) &&
           write_wb_gains(cam, &gains, true);
}

static bool apply_tune(arducam_t *cam)
{
    if (!apply_sensor_tune(cam) || !apply_ae(cam)) {
        return false;
    }
    apply_denoise(cam);
    return true;
}

/*
 * Before each picture: what the sensor's control stands at, for the two
 * things the driver decides picture by picture. Two or three register
 * reads, and nothing at all unless one of the two is on.
 */
static bool sensor_follow(arducam_t *cam)
{
    uint8_t gain, aec, yavg;
    cam->wb_skip = false;
    if (!cam->ae_on && !cam->wb_on) {
        return true;
    }
    if (!arducam_sensor_read(cam, ARDUCAM_BANK_SENSOR, OV_GAIN, &gain) ||
        !arducam_sensor_read(cam, ARDUCAM_BANK_SENSOR, OV_AEC, &aec)) {
        /* For the white balance alone this is no reason to take no picture. */
        cam->light = 0;
        return !cam->ae_on;
    }
    unsigned g = gain_x16(gain), lines = (unsigned)aec * 4u + 1u;
    if (cam->ae_on) {
        /* Too dark or too bright as the sensor's own gain control sees it:
         * it wants its brightness reading between AEB and AEW. */
        const uint8_t *level = AE_LEVEL[cam->tune.ae_level + 2];
        if (!arducam_sensor_read(cam, ARDUCAM_BANK_SENSOR, OV_YAVG, &yavg)) {
            return false;
        }
        int bright = yavg > level[0] ? 1 : yavg < level[1] ? -1 : 0;
        if (cam3a_ae_step(&cam->ae, g, cam->tune.gain_max * 16u, bright) && !write_exposure(cam, cam->ae.lines)) {
            return false;
        }
        lines = cam->ae.lines;
    }
    /* White balance: not from a picture whose brightness is still moving. */
    uint32_t light = g * lines, was = cam->light;
    uint32_t moved = light > was ? light - was : was - light;
    cam->light = light;
    if (cam->wb_on && was != 0 && moved * LIGHT_MOVING_SHARE > was && cam->wb_skipped < WB_SKIP_MAX) {
        cam->wb_skip = true;
        cam->wb_skipped++;
    } else {
        cam->wb_skipped = 0;
    }
    return true;
}

/* Set the sensor up. read_width: the read-out is chosen as for a picture
 * of at least this width, which arducam_calibrate_wb() needs: a small
 * picture from the read-out of a large one. */
static bool sensor_setup(arducam_t *cam, arducam_format_t format, int width, int height, int read_width)
{
    if (format != ARDUCAM_FORMAT_YUYV && format != ARDUCAM_FORMAT_JPEG) {
        set_error("there is no picture format %d", (int)format);
        return false;
    }
    if (width < 64 || width > 1600 || width % 4 != 0 || width * 3 != height * 4) {
        set_error("%d x %d is not allowed: 4:3 with a width divisible by 4, from 64 x 48 to 1600 x 1200",
                  width, height);
        return false;
    }
    if (format == ARDUCAM_FORMAT_YUYV && width > YUYV_MAX_WIDTH) {
        set_error("%d x %d is too large for YUYV: no clock was found at which pictures wider than %d "
                  "arrive without wrong bytes. Use JPEG", width, height, YUYV_MAX_WIDTH);
        return false;
    }

    /* Nobody set limits: those for this format (arducam.h). Both leave
     * `warm` at 0, so the white balance's target needs no change. */
    if (!cam->tune_given) {
        cam->tune = format == ARDUCAM_FORMAT_JPEG ? (arducam_tune_t)ARDUCAM_TUNE_JPEG_DEFAULT
                                                  : (arducam_tune_t)ARDUCAM_TUNE_DEFAULT;
    }

    /* The smallest read-out of the sensor that still covers the picture:
     * the fewer pixels it reads, the more pictures a second it sends. */
    const uint8_t (*mode)[2];
    int mode_len, max_x, max_y;
    uint8_t pclk = 8;
    /* lines: what the sensor reads for one picture (OV2640 datasheet);
     * bd50 and bd60: its lines in 1/100 s and 1/120 s at the undivided
     * clock (OmniVision's application notes; the UXGA pair is the one the
     * Linux driver uses). */
    int lines, bd50, bd60;
    if (read_width < width) {
        read_width = width;
    }
    if (read_width <= 400) {
        mode = ov2640_settings_to_cif;
        mode_len = ESP_TABLE_LEN(ov2640_settings_to_cif);
        max_x = 400;
        max_y = 296;
        lines = 336, bd50 = 0xCA, bd60 = 0xA8;
        cam->readout = 0;
    } else if (read_width <= 800) {
        mode = ov2640_settings_to_svga;
        mode_len = ESP_TABLE_LEN(ov2640_settings_to_svga);
        max_x = 800;
        max_y = 600;
        lines = 672, bd50 = 0xCA, bd60 = 0xA8;
        cam->readout = 1;
    } else {
        mode = ov2640_settings_to_uxga;
        mode_len = ESP_TABLE_LEN(ov2640_settings_to_uxga);
        max_x = 1600;
        max_y = 1200;
        pclk = 12;
        lines = 1248, bd50 = 0xBB, bd60 = 0x9C;
        cam->readout = 2;
    }
    uint8_t clkrc = JPEG_CLKRC;
    if (format == ARDUCAM_FORMAT_YUYV) {
        const yuyv_clock_t *clock = &YUYV_CLOCK[0];
        while (width > clock->max_width) {
            clock++;            /* ends at the last row: the width was checked above */
        }
        clkrc = clock->clkrc;
        pclk = clock->dvp_sp;
    }

    /* The DSP scales the read-out down to the picture. Its registers
     * count in units of 4 pixels. */
    int mx = max_x / 4, my = max_y / 4, w = width / 4, h = height / 4;
    const uint8_t window[][2] = {
        {0xFF, 0x00},
        {0x51, (uint8_t)mx},
        {0x52, (uint8_t)my},
        {0x53, 0x00},
        {0x54, 0x00},
        {0x55, (uint8_t)(((my >> 1) & 0x80) | ((mx >> 5) & 0x08))},
        {0x57, (uint8_t)((mx >> 2) & 0x80)},
        {0x5A, (uint8_t)w},
        {0x5B, (uint8_t)h},
        {0x5C, (uint8_t)(((h >> 6) & 0x04) | ((w >> 8) & 0x03))},
    };

    cam->mode_set = false;
    cam->started = false;   /* a picture on its way has the old format */
    cam->wb_on = false;
    cam->wb_skip = false;
    cam->light = 0;
    cam->ae_on = false;         /* the reset below undoes what these two wrote */
    cam->mains_regs = false;
    cam->tnr_on = false;
    cam->width = (uint16_t)width;
    cam->height = (uint16_t)height;
    cam->lines = (uint16_t)lines;
    cam->frame_lines = (uint16_t)lines;
    cam->flicker_x16 = 0;
    cam->bd50 = (uint8_t)bd50;
    cam->bd60 = (uint8_t)bd60;
    cam->yuyv = format == ARDUCAM_FORMAT_YUYV;
    cam->base_div = (uint8_t)(clkrc + 1);
    cam->base_pclk = pclk;
    tune_clock(cam, &clkrc, &pclk);

    cam->bank = -1;
    if (!arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_COM7, OV_COM7_RESET)) {
        return false;
    }
    cam->bank = -1;
    osal_sleep_ms(50);
    if (!sensor_table(cam, ov2640_settings_cif, ESP_TABLE_LEN(ov2640_settings_cif)) ||
        !arducam_sensor_write(cam, ARDUCAM_BANK_DSP, OV_R_BYPASS, 0x01) ||
        !sensor_table(cam, mode, mode_len) ||
        !sensor_table(cam, window, TABLE_LEN(window)) ||
        !arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_CLKRC, clkrc) ||
        !arducam_sensor_write(cam, ARDUCAM_BANK_DSP, OV_R_DVP_SP, pclk) ||
        !arducam_sensor_write(cam, ARDUCAM_BANK_DSP, OV_R_BYPASS, 0x00)) {
        return false;
    }
    osal_sleep_ms(10);
    bool ok = format == ARDUCAM_FORMAT_JPEG
        ? sensor_table(cam, ov2640_settings_jpeg3, ESP_TABLE_LEN(ov2640_settings_jpeg3))
        : sensor_table(cam, ov2640_settings_yuv422, ESP_TABLE_LEN(ov2640_settings_yuv422));
    if (!ok) {
        return false;
    }
    osal_sleep_ms(10);
    if (!apply_tune(cam) || !arducam_chip_write(cam, ARDUCAM_REG_TIMING, TIMING_VSYNC)) {
        return false;
    }
    cam->mode_set = true;
    return true;
}

bool arducam_set_mode(arducam_t *cam, arducam_format_t format, int width, int height)
{
    return sensor_setup(cam, format, width, height, width);
}

bool arducam_set_tune(arducam_t *cam, const arducam_tune_t *tune)
{
    if (tune->ae_level < -2 || tune->ae_level > 2 || gain_code(tune->gain_max) < 0 ||
        (tune->slow != 1 && tune->slow != 2 && tune->slow != 4)) {
        set_error("tune: the brightness must be -2 to 2, the highest gain 2, 4, 8, 16, 32, 64 or 128, slow 1, 2 or 4");
        return false;
    }
    if (tune->awb > ARDUCAM_AWB_HOLD || tune->warm > 4 || tune->denoise > 1) {
        set_error("tune: the white balance must be one of ARDUCAM_AWB_..., warm 0 to 4 and denoise 0 or 1");
        return false;
    }
    if ((tune->mains != 0 && tune->mains != 50 && tune->mains != 60) ||
        (tune->line_hz != 0 && (tune->line_hz < LINE_HZ_MIN || tune->line_hz > LINE_HZ_MAX))) {
        set_error("tune: mains must be 0, 50 or 60, and line_hz 0 or %d to %d", LINE_HZ_MIN, LINE_HZ_MAX);
        return false;
    }
    if (tune->ae > ARDUCAM_AE_FLICKERS || (tune->ae == ARDUCAM_AE_FLICKERS && tune->mains == 0)) {
        set_error("tune: ae must be one of ARDUCAM_AE_..., and ARDUCAM_AE_FLICKERS needs mains 50 or 60");
        return false;
    }
    cam->tune = *tune;
    cam->tune_given = true;
    /* A phone's white under LED lamps was at U - 128 = -8, V - 128 = 6. */
    cam3a_set_target(&cam->wb, -2 * tune->warm, 3 * tune->warm / 2);
    if (!cam->mode_set) {
        return true;            /* arducam_set_mode() writes it */
    }
    uint8_t clkrc, pclk;
    tune_clock(cam, &clkrc, &pclk);
    return arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_CLKRC, clkrc) &&
           arducam_sensor_write(cam, ARDUCAM_BANK_DSP, OV_R_DVP_SP, pclk) &&
           apply_tune(cam);
}

void arducam_get_tune(arducam_t *cam, arducam_tune_t *tune)
{
    *tune = cam->tune;
}

bool arducam_get_status(arducam_t *cam, arducam_status_t *status)
{
    uint8_t gain, aec, reg04, reg45, yavg;
    if (!arducam_sensor_read(cam, ARDUCAM_BANK_SENSOR, OV_GAIN, &gain) ||
        !arducam_sensor_read(cam, ARDUCAM_BANK_SENSOR, OV_AEC, &aec) ||
        !arducam_sensor_read(cam, ARDUCAM_BANK_SENSOR, OV_REG04, &reg04) ||
        !arducam_sensor_read(cam, ARDUCAM_BANK_SENSOR, OV_REG45, &reg45) ||
        !arducam_sensor_read(cam, ARDUCAM_BANK_SENSOR, OV_YAVG, &yavg)) {
        return false;
    }
    status->gain_x16 = (uint16_t)gain_x16(gain);
    status->exposure = (uint16_t)(((reg45 & 0x3Fu) << 10) | ((unsigned)aec << 2) | (reg04 & 0x03u));
    status->luma = yavg;
    status->clock_div = cam->clock_div;
    status->denoise = cam->tnr_on;
    status->flickers = cam->ae_on ? cam->ae.flickers : 0;
    status->frame_lines = cam->frame_lines;
    status->flicker_x16 = cam->flicker_x16;
    status->line_hz = cam->line_hz;
    status->wb_r = status->wb_b = status->wb_state = 0;
    if (cam->wb_on || cam->tune.awb == ARDUCAM_AWB_HOLD ||
        (cam->tune.awb == ARDUCAM_AWB_AUTO && !cam->yuyv && cam->wb_cal)) {
        cam3a_gains_t gains;
        cam3a_get_gains(&cam->wb, &gains);
        status->wb_r = gains.r;
        status->wb_b = gains.b;
        status->wb_state = (uint8_t)cam3a_state(&cam->wb);
    }
    return true;
}

bool arducam_test_pattern(arducam_t *cam, bool on)
{
    uint8_t com7;
    if (!arducam_sensor_read(cam, ARDUCAM_BANK_SENSOR, OV_COM7, &com7)) {
        return false;
    }
    com7 = on ? (uint8_t)(com7 | OV_COM7_BARS) : (uint8_t)(com7 & ~OV_COM7_BARS);
    return arducam_sensor_write(cam, ARDUCAM_BANK_SENSOR, OV_COM7, com7);
}

/* ---- Pictures ----------------------------------------------------------- */

bool arducam_capture_start(arducam_t *cam)
{
    /* What the last picture said about the colours, if it was read whole.
     * New gains go to the sensor before the next picture starts. */
    cam3a_gains_t gains;
    cam->started = false;
    if (cam->wb_on && cam3a_end(&cam->wb, &gains) && !write_wb_gains(cam, &gains, false)) {
        return false;
    }
    if (!sensor_follow(cam)) {
        return false;
    }
    /* One picture for each start; clear the "done" flag of the last one. */
    if (!arducam_chip_write(cam, ARDUCAM_REG_FRAMES, 0x00) ||
        !arducam_chip_write(cam, ARDUCAM_REG_FIFO, FIFO_CLEAR) ||
        !arducam_chip_write(cam, ARDUCAM_REG_FIFO, FIFO_START)) {
        return false;
    }
    cam->started = true;
    return true;
}

bool arducam_capture_wait(arducam_t *cam, uint32_t timeout_ms, uint32_t *bytes)
{
    if (bytes != NULL) {
        *bytes = 0;
    }
    if (!cam->started) {
        set_error("no picture was started: call arducam_capture_start() first");
        return false;
    }
    /* Whatever comes of it, this picture is not waited for twice. */
    cam->started = false;
    uint64_t end = osal_time_ms() + timeout_ms;
    for (;;) {
        uint8_t status;
        if (!arducam_chip_read(cam, ARDUCAM_REG_STATUS, &status)) {
            return false;
        }
        if ((status & STATUS_DONE) != 0) {
            break;
        }
        if (osal_time_ms() >= end) {
            set_error("no complete picture within %u ms: the sensor sends none, or the ArduChip does not see it",
                      (unsigned)timeout_ms);
            return false;
        }
        osal_sleep_ms(5);
    }
    uint8_t size[3];
    for (int i = 0; i < 3; i++) {
        if (!arducam_chip_read(cam, (uint8_t)(ARDUCAM_REG_FIFO_SIZE + i), &size[i])) {
            return false;
        }
    }
    uint32_t len = ((uint32_t)(size[2] & 0x7F) << 16) | ((uint32_t)size[1] << 8) | size[0];
    if (len <= FIFO_EXTRA || len >= FIFO_BYTES) {
        if (bytes != NULL) {
            *bytes = 0;
        }
        set_error("the FIFO reports %u bytes, which is no picture", (unsigned)len);
        return false;
    }
    if (bytes != NULL) {
        *bytes = len - FIFO_EXTRA;
    }
    if (cam->wb_on && !cam->wb_skip) {
        cam3a_begin(&cam->wb, cam->width, cam->height);
    }
    if (cam->tnr_on) {
        tnr_begin(&cam->tnr);
    }
    return true;
}

bool arducam_capture(arducam_t *cam, uint32_t timeout_ms, uint32_t *bytes)
{
    if (!arducam_capture_start(cam)) {
        if (bytes != NULL) {
            *bytes = 0;
        }
        return false;
    }
    return arducam_capture_wait(cam, timeout_ms, bytes);
}

/* ---- White balance for JPEG --------------------------------------------- */

/* The pictures the white balance is found on: YUYV of this size, or twice
 * as large from the largest read-out, so that the sensor never scales
 * down by more than 5. Found on the board: the gains differ between the
 * read-outs (red/blue 3F/56 for pictures up to 400 wide, blue beyond 62
 * above), so they are found with the read-out the JPEG pictures use. */
#define CAL_WIDTH           160
#define CAL_HEIGHT          120

/* Pictures in a row with the same gains, while tracking, that count as
 * "stands still". */
#define CAL_CALM            8

bool arducam_calibrate_wb(arducam_t *cam, uint32_t timeout_ms)
{
    uint32_t row[CAL_WIDTH * 2 / 4];            /* uint32_t: aligned for SPI */
    bool was_set = cam->mode_set, was_yuyv = cam->yuyv;
    int width = cam->width, height = cam->height, calm = 0;
    int scale = was_set && width > 800 ? 2 : 1;
    int cal_w = CAL_WIDTH * scale, cal_h = CAL_HEIGHT * scale;
    bool ok = false;

    if (cam->tune.awb != ARDUCAM_AWB_AUTO) {
        set_error("calibrate: the white balance is not ARDUCAM_AWB_AUTO");
        return false;
    }
    cam->calibrating = true;        /* these pictures are not filtered */
    if (!sensor_setup(cam, ARDUCAM_FORMAT_YUYV, cal_w, cal_h, was_set ? width : cal_w)) {
        cam->calibrating = false;
        return false;
    }
    uint64_t end = osal_time_ms() + timeout_ms;
    cam3a_gains_t last, now;
    cam3a_get_gains(&cam->wb, &last);
    while (calm < CAL_CALM) {
        uint32_t bytes;
        if (osal_time_ms() >= end) {
            set_error("calibrate: the white balance did not stand still within %u ms: is something white in view?",
                      (unsigned)timeout_ms);
            break;
        }
        /* Reading the picture is what feeds the white balance. */
        ok = arducam_capture(cam, 1000, &bytes) && bytes == (uint32_t)cal_w * (uint32_t)cal_h * 2u;
        for (int y = 0; ok && y < cal_h * scale; y++) {
            ok = arducam_fifo_read(cam, (uint8_t *)row, sizeof(row));
        }
        if (!ok) {
            break;
        }
        if (cam->wb_skip) {
            continue;           /* left out, because the brightness still moved: it says nothing */
        }
        cam3a_get_gains(&cam->wb, &now);
        bool same = now.r == last.r && now.b == last.b;
        calm = same && cam3a_state(&cam->wb) == CAM3A_TRACK ? calm + 1 : 0;
        last = now;
    }
    bool found = calm >= CAL_CALM;
    cam->calibrating = false;
    if (found) {
        cam->wb_cal = true;
    }
    /* Back to what was set up, also after a failure. The reason of a
     * failure above must outlive this. */
    char keep[sizeof(s_error)];
    memcpy(keep, s_error, sizeof(keep));
    if (was_set && !arducam_set_mode(cam, was_yuyv ? ARDUCAM_FORMAT_YUYV : ARDUCAM_FORMAT_JPEG, width, height)) {
        return false;
    }
    if (!found) {
        memcpy(s_error, keep, sizeof(s_error));
    }
    return found;
}
