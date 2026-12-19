/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/*
 * 11_protobuf - protobuf messages with nanopb: encode, store, read back, decode.
 *
 * The message is described in main/sensor.proto. The build turns that file
 * into sensor.pb.h and sensor.pb.c (see main/CMakeLists.txt): the C
 * structure demo_Reading, and demo_Reading_fields, which tells pb_encode()
 * and pb_decode() how the structure maps to bytes.
 *
 * At every start the board decodes the reading the previous start stored,
 * prints it, and stores a new one. No network is used.
 */
#include <stdio.h>
#include <string.h>

#include <pb_decode.h>
#include <pb_encode.h>

#include "diag.h"
#include "sensor.pb.h"
#include "storage.h"

#define FILE_PATH  "demo/reading.pb"

static void print_reading(const char *what, const demo_Reading *r)
{
    int tenths = (int)(r->temperature * 10.0f + 0.5f);
    printf("%s: #%u from \"%s\", %d.%d %s, history", what, (unsigned)r->sequence, r->sensor,
           tenths / 10, tenths % 10, r->unit == demo_Unit_CELSIUS ? "C" : "F");
    for (pb_size_t i = 0; i < r->history_count; i++) {
        printf(" %d", (int)r->history[i]);
    }
    printf(", id");
    for (pb_size_t i = 0; i < r->id.size; i++) {
        printf(" %02x", r->id.bytes[i]);
    }
    printf("\n");
}

void app_main(void)
{
    /* demo_Reading_size: the most bytes an encoded Reading can take. */
    uint8_t buf[demo_Reading_size];
    demo_Reading reading = demo_Reading_init_zero;

    if (!storage_mount()) {
        printf("storage: mount failed\n");
        return;
    }

    /* 1. Decode what the previous start stored: bytes to structure. */
    long len = storage_read(FILE_PATH, buf, sizeof(buf));
    if (len < 0) {
        printf("No stored reading yet: this is the first start\n");
    } else {
        pb_istream_t in = pb_istream_from_buffer(buf, (size_t)len);
        if (pb_decode(&in, demo_Reading_fields, &reading)) {
            print_reading("Stored", &reading);
        } else {
            printf("The stored reading cannot be decoded: %s\n", PB_GET_ERROR(&in));
            reading = (demo_Reading)demo_Reading_init_zero;
        }
    }

    /* 2. Make the next reading. Texts and lists are plain arrays inside
     *    the structure; their sizes come from main/sensor.options. */
    const pb_size_t room = sizeof(reading.history) / sizeof(reading.history[0]);
    if (reading.sequence > 0) {
        if (reading.history_count == room) {    /* full: drop the oldest */
            memmove(&reading.history[0], &reading.history[1], (room - 1) * sizeof(reading.history[0]));
            reading.history_count--;
        }
        reading.history[reading.history_count++] = (int32_t)(reading.temperature * 10.0f + 0.5f);
    }
    reading.sequence++;
    strcpy(reading.sensor, "kitchen");
    reading.temperature = 20.0f + 0.5f * (float)(reading.sequence % 10);
    reading.unit = demo_Unit_CELSIUS;
    reading.id.size = 6;
    memcpy(reading.id.bytes, "\x30\xae\xa4\x01\x02\x03", 6);
    print_reading("New   ", &reading);

    /* 3. Encode: structure to bytes. */
    pb_ostream_t out = pb_ostream_from_buffer(buf, sizeof(buf));
    if (!pb_encode(&out, demo_Reading_fields, &reading)) {
        printf("Encoding failed: %s\n", PB_GET_ERROR(&out));
        return;
    }
    printf("Encoded in %u bytes (at most %u; the C structure is %u):\n  ", (unsigned)out.bytes_written,
           (unsigned)demo_Reading_size, (unsigned)sizeof(reading));
    for (size_t i = 0; i < out.bytes_written; i++) {
        printf("%02x", buf[i]);
    }
    printf("\n");

    /* 4. Store the bytes. They are what would go over a network as well. */
    if (!storage_write(FILE_PATH, buf, out.bytes_written)) {
        printf("storage: write failed\n");
        return;
    }
    printf("Stored as %s. Reset the board to see it read back.\n", FILE_PATH);
    diag_print();
}
