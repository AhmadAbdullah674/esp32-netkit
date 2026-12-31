/* SPDX-FileCopyrightText: 2026 Ahmad Abdullah
 * SPDX-License-Identifier: Apache-2.0 */

/* A stand-in for Unity on a computer, for app_tests/main/test_h264e.c.
 * It has TEST_CASE and the asserts that file uses, and it sends the calls
 * that make a stream through host.c, which writes the streams to files. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "h264e.h"

void host_register(const char *name, void (*run)(void), int line);
void host_fail(int line, const char *message) __attribute__((noreturn));
void host_fail_values(int line, const char *message, long long expected, long long actual, int hex)
    __attribute__((noreturn));

#define HOST_CAT2(a, b) a##b
#define HOST_CAT(a, b) HOST_CAT2(a, b)
#define TEST_CASE(name, tags) \
    static void HOST_CAT(host_test_, __LINE__)(void); \
    __attribute__((constructor)) static void HOST_CAT(host_add_, __LINE__)(void) \
    { \
        host_register(name, HOST_CAT(host_test_, __LINE__), __LINE__); \
    } \
    static void HOST_CAT(host_test_, __LINE__)(void)

#define TEST_FAIL_MESSAGE(m) host_fail(__LINE__, (m))
#define TEST_ASSERT_TRUE_MESSAGE(c, m) \
    do { \
        if (!(c)) { \
            host_fail(__LINE__, (m)); \
        } \
    } while (0)
#define TEST_ASSERT_FALSE_MESSAGE(c, m) \
    do { \
        if (c) { \
            host_fail(__LINE__, (m)); \
        } \
    } while (0)
#define TEST_ASSERT_NOT_NULL_MESSAGE(p, m) TEST_ASSERT_TRUE_MESSAGE((p) != NULL, m)
#define HOST_EQUAL(e, a, m, hex) \
    do { \
        long long host_e = (long long)(e), host_a = (long long)(a); \
        if (host_e != host_a) { \
            host_fail_values(__LINE__, (m), host_e, host_a, hex); \
        } \
    } while (0)
#define TEST_ASSERT_EQUAL_INT_MESSAGE(e, a, m) HOST_EQUAL(e, a, m, 0)
#define TEST_ASSERT_EQUAL_UINT_MESSAGE(e, a, m) HOST_EQUAL(e, a, m, 0)
#define TEST_ASSERT_EQUAL_HEX8_MESSAGE(e, a, m) HOST_EQUAL(e, a, m, 1)

/* The calls that begin an encoder and begin and end a picture go through host.c. */
h264e_t *host_h264e_init(const h264e_config_t *cfg, void *memory, size_t memory_bytes);
bool host_h264e_begin(h264e_t *enc, bool key, uint8_t *out, size_t cap);
size_t host_h264e_end(h264e_t *enc, h264e_picture_t *info);
#define h264e_init host_h264e_init
#define h264e_begin host_h264e_begin
#define h264e_end host_h264e_end
