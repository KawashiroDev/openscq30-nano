/*
 * test_cases.h — the shape of tests/openscq30_cases.c, OpenSCQ30's device tests as data
 * (tools/extract_tests.py): state packets in, setting values out, and settings in, packets out.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef TEST_CASES_H
#define TEST_CASES_H

#include <stdint.h>

enum { TV_STR, TV_NONE, TV_BOOL, TV_INT, TV_VEC };

typedef struct {
    int kind;
    const char *s;
    int i;
    int n;
    int16_t v[16];
} tc_value_t;

#define VS(x)       { TV_STR, x, 0, 0, { 0 } }
#define VNONE()     { TV_NONE, 0, 0, 0, { 0 } }
#define VB(b)       { TV_BOOL, 0, b, 0, { 0 } }
#define VI(x)       { TV_INT, 0, x, 0, { 0 } }
#define VV(n, ...)  { TV_VEC, 0, 0, n, { __VA_ARGS__ } }

typedef struct { const char *id; tc_value_t value; } tc_setting_t;
typedef struct { uint8_t c0, c1; const uint8_t *data; unsigned len; } tc_response_t;
typedef tc_response_t tc_packet_t;

typedef struct {
    const tc_setting_t *settings;
    unsigned n_settings;
    const tc_packet_t *packets;
    unsigned n_packets;
    const tc_setting_t *after;      /* values the test checks once the change is made */
    unsigned n_after;
} tc_set_t;

typedef struct {
    const char *model, *name;
    const tc_response_t *resp;
    unsigned n_resp;
    const tc_setting_t *values;
    unsigned n_values;
    const tc_set_t *sets;
    unsigned n_sets;
} tc_case_t;

extern const tc_case_t tc_cases[];
extern const unsigned tc_case_count;

#endif
