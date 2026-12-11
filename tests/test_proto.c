/*
 * Host tests for proto/scq_proto.c: framing, stream reassembly and the equalizer's dynamic range
 * compression (checked against OpenSCQ30's f64 formula). The models are tested in test_device.c.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "scq_proto.h"
#include "fixtures_a3955.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)
#define CHECK_EQ(a, b) do { long _a = (long)(a), _b = (long)(b); if (_a != _b) { \
    printf("FAIL %s:%d: %s == %ld, expected %ld\n", __FILE__, __LINE__, #a, _a, _b); failures++; } } while (0)

static void test_framing(void)
{
    uint8_t b[32];
    static const uint8_t expect[] = { 0x08, 0xee, 0x00, 0x00, 0x00, 0x01, 0x01, 0x0a, 0x00, 0x02 };
    unsigned n = scq_encode(b, sizeof b, 0x01, 0x01, 0, 0, 1);
    CHECK_EQ(n, sizeof expect);
    CHECK(memcmp(b, expect, sizeof expect) == 0);
    CHECK_EQ(scq_encode(b, 5, 1, 1, 0, 0, 1), 0);
    /* without checksum (a3116): no trailing byte, length counts the header and body only */
    n = scq_encode(b, sizeof b, 0x01, 0x81, (const uint8_t *)"\7", 1, 0);
    CHECK_EQ(n, SCQ_HDR_LEN + 1);
    CHECK_EQ(b[7], SCQ_HDR_LEN + 1);
    CHECK_EQ(b[SCQ_HDR_LEN], 7);
}

/* Reference: OpenSCQ30's apply_drc in f64, same expression order. */
static void drc_ref(const int16_t in[10], int16_t out[10])
{
    const double S = 0.85, L = 0.95;
    double adj[10];
    for (int i = 0; i < 10; i++) adj[i] = in[i] / 10.0;
    double lows = adj[2] * 0.81 * S, highs = adj[5] * 0.81 * S;
    const double C[8][8] = {
        { 1.26, -0.71 * S, 0.177, -0.0494, 0.0345, -0.0197, 0.0075, -0.00217 },
        { -0.71 * S, 1.73 * L, 0.0, 0.204, -0.068, 0.045, -0.0235, 0.0075 },
        { 0.177, -0.81 * S, 1.73 * L, -0.81 * S, 0.208, -0.07, 0.045, -0.0197 },
        { -0.0494, 0.204, 0.0, 1.73 * L, -0.82 * S, 0.208, -0.068, 0.0345 },
        { 0.0345, -0.068, 0.208, -0.82 * S, 1.73 * L, 0.0, 0.204, -0.0494 },
        { -0.0197, 0.045, -0.07, 0.208, -0.81 * S, 1.73 * L, -0.81 * S, 0.177 },
        { 0.0075, -0.0235, 0.045, -0.068, 0.204, 0.0, 1.83 * L, -0.71 * S },
        { -0.00217, 0.0075, -0.0197, 0.0345, -0.0494, 0.177, -0.71 * S, 1.5 },
    };
    for (int i = 0; i < 8; i++) {
        double acc = 0.0;
        for (int j = 0; j < 8; j++) {
            if ((i == 1 || i == 3) && j == 2) acc = acc - lows;
            else if ((i == 4 || i == 6) && j == 5) acc = acc - highs;
            else acc = acc + adj[j] * C[i][j];
        }
        double v = round((acc / 10.0) * 10.0);
        if (v < -120) v = -120;
        if (v > 134) v = 134;
        out[i] = (int16_t)v;
    }
    out[8] = 0;
    out[9] = -120;
}

static void test_drc(void)
{
    int16_t in[10], a[10], b[10];
    unsigned mismatches = 0, total = 0;
    srand(12345);
    for (unsigned t = 0; t < 200000; t++) {
        for (int i = 0; i < 10; i++) in[i] = (int16_t)(rand() % 121 - 60);   /* the UI's range */
        in[8] = 0;
        in[9] = -120;
        scq_eq_apply_drc(in, a, 10, -120, 134);
        drc_ref(in, b);
        total++;
        if (memcmp(a, b, sizeof a)) mismatches++;
    }
    printf("DRC: %u/%u inputs differ from the f64 reference\n", mismatches, total);
    CHECK_EQ(mismatches, 0);
}

static void test_rx_stream(void)
{
    /* wrap fx0 in an inbound frame, prefix garbage and a corrupted copy, deliver in odd chunks */
    static uint8_t stream[2048];
    unsigned n = 0, plen = SCQ_HDR_LEN + sizeof fx0 + 1;
    const uint8_t hdr[5] = { 0x09, 0xff, 0x00, 0x00, 0x01 };
    stream[n++] = 0x42; stream[n++] = 0x09; stream[n++] = 0xff;            /* junk incl. a partial header */
    for (int copy = 0; copy < 2; copy++) {
        unsigned s = n;
        memcpy(stream + n, hdr, 5); n += 5;
        stream[n++] = 0x01; stream[n++] = 0x01;
        stream[n++] = (uint8_t)plen; stream[n++] = (uint8_t)(plen >> 8);
        memcpy(stream + n, fx0, sizeof fx0); n += sizeof fx0;
        stream[n] = scq_checksum(stream + s, n - s); n++;
        if (copy == 0) stream[s + 20] ^= 0x55;                             /* corrupt the first copy */
    }
    /* a sound-mode notification: transparency */
    {
        uint8_t body[7] = { 1, 0x51, 0, 2, 1, 0xff, 1 };
        unsigned s = n;
        memcpy(stream + n, hdr, 5); n += 5;
        stream[n++] = 0x06; stream[n++] = 0x01;
        stream[n++] = SCQ_HDR_LEN + 7 + 1; stream[n++] = 0;
        memcpy(stream + n, body, 7); n += 7;
        stream[n] = scq_checksum(stream + s, n - s); n++;
    }

    static scq_rx_t rx;
    scq_packet_t pkt;
    unsigned got = 0, off = 0, state_len = 0, notify_ambient = 0xff;
    scq_rx_reset(&rx, 1);
    while (off < n) {
        unsigned chunk = 1 + (off * 7) % 37;
        if (chunk > n - off) chunk = n - off;
        scq_rx_push(&rx, stream + off, chunk);
        off += chunk;
        while (scq_rx_next(&rx, &pkt)) {
            got++;
            if (pkt.cmd0 == 0x01 && pkt.cmd1 == 0x01) state_len = pkt.body_len;
            if (pkt.cmd0 == 0x06 && pkt.cmd1 == 0x01) notify_ambient = pkt.body[0];
        }
    }
    CHECK_EQ(got, 2);                     /* the good state packet and the notification */
    CHECK_EQ(rx.bad_checksum, 1);
    CHECK_EQ(state_len, sizeof fx0);
    CHECK_EQ(notify_ambient, 1);
}

int main(void)
{
    test_framing();
    test_drc();
    test_rx_stream();
    if (failures) { printf("%d check(s) failed\n", failures); return 1; }
    printf("test_proto: all passed\n");
    return 0;
}
