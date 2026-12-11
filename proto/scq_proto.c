/*
 * scq_proto.c — Soundcore packet framing and the equalizer DRC. See scq_proto.h.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "scq_proto.h"

static void mcopy(void *d, const void *s, unsigned n)
{
    uint8_t *dd = (uint8_t *)d;
    const uint8_t *ss = (const uint8_t *)s;
    for (unsigned i = 0; i < n; i++) dd[i] = ss[i];
}

static void mmove(uint8_t *d, const uint8_t *s, unsigned n)
{
    if (d < s) { for (unsigned i = 0; i < n; i++) d[i] = s[i]; }
    else       { for (unsigned i = n; i > 0; i--) d[i - 1] = s[i - 1]; }
}

/* ---- framing ------------------------------------------------------------------------------ */
static const uint8_t k_out_hdr[5] = { 0x08, 0xee, 0x00, 0x00, 0x00 };
static const uint8_t k_in_hdr[5]  = { 0x09, 0xff, 0x00, 0x00, 0x01 };

uint8_t scq_checksum(const uint8_t *p, unsigned n)
{
    uint8_t s = 0;
    for (unsigned i = 0; i < n; i++) s = (uint8_t)(s + p[i]);
    return s;
}

unsigned scq_encode(uint8_t *out, unsigned cap, uint8_t c0, uint8_t c1,
                    const uint8_t *body, unsigned body_len, int checksum)
{
    unsigned total = SCQ_HDR_LEN + body_len + (checksum ? 1u : 0u);
    if (total > cap || total > 0xffffu) return 0;
    mcopy(out, k_out_hdr, 5);
    out[5] = c0;
    out[6] = c1;
    out[7] = (uint8_t)(total & 0xffu);
    out[8] = (uint8_t)(total >> 8);
    if (body_len) mcopy(out + SCQ_HDR_LEN, body, body_len);
    if (checksum) out[total - 1u] = scq_checksum(out, total - 1u);
    return total;
}

void scq_rx_reset(scq_rx_t *rx, int checksum)
{
    rx->len = 0;
    rx->consumed = 0;
    rx->checksum = checksum ? 1 : 0;
}

unsigned scq_rx_push(scq_rx_t *rx, const uint8_t *data, unsigned n)
{
    if (rx->consumed) {                       /* compact: drop what has been handed out */
        mmove(rx->buf, rx->buf + rx->consumed, rx->len - rx->consumed);
        rx->len -= rx->consumed;
        rx->consumed = 0;
    }
    unsigned room = (unsigned)sizeof rx->buf - rx->len;
    if (n > room) {
        /* A packet can never be larger than the buffer, so a full buffer holds garbage:
         * start over rather than wedge. */
        if (room == 0) { rx->dropped += rx->len; rx->len = 0; room = sizeof rx->buf; }
        if (n > room) { rx->dropped += n - room; n = room; }
    }
    mcopy(rx->buf + rx->len, data, n);
    rx->len += n;
    return n;
}

int scq_rx_next(scq_rx_t *rx, scq_packet_t *pkt)
{
    for (;;) {
        unsigned avail = rx->len - rx->consumed;
        const uint8_t *p = rx->buf + rx->consumed;
        if (avail < 5u) return 0;
        unsigned i = 0;
        while (i < 5u && p[i] == k_in_hdr[i]) i++;
        if (i < 5u) { rx->consumed++; rx->dropped++; continue; }   /* resync byte by byte */
        if (avail < SCQ_HDR_LEN) return 0;
        unsigned total = (unsigned)p[7] | ((unsigned)p[8] << 8);
        unsigned ck = rx->checksum ? 1u : 0u;
        if (total < SCQ_HDR_LEN + ck || total > SCQ_MAX_PACKET || total > sizeof rx->buf) {
            rx->consumed++; rx->dropped++;
            continue;
        }
        if (avail < total) return 0;
        if (ck && scq_checksum(p, total - 1u) != p[total - 1u]) {
            rx->bad_checksum++;
            rx->consumed++; rx->dropped++;
            continue;
        }
        pkt->cmd0 = p[5];
        pkt->cmd1 = p[6];
        pkt->body = p + SCQ_HDR_LEN;
        pkt->body_len = total - SCQ_HDR_LEN - ck;
        rx->consumed += total;
        return 1;
    }
}

/* OpenSCQ30's VolumeAdjustments::apply_drc, reproduced operation for operation in IEEE doubles so the
 * bytes match it exactly (an exact integer version differs on rounding ties). The nano builds are
 * soft-float, so this is libgcc's integer double emulation, not FP instructions. */
#define DRC_S 0.85
#define DRC_L 0.95
static const double k_drc[8][8] = {
    { 1.26, -0.71 * DRC_S, 0.177, -0.0494, 0.0345, -0.0197, 0.0075, -0.00217 },
    { -0.71 * DRC_S, 1.73 * DRC_L, 0.0, 0.204, -0.068, 0.045, -0.0235, 0.0075 },
    { 0.177, -0.81 * DRC_S, 1.73 * DRC_L, -0.81 * DRC_S, 0.208, -0.07, 0.045, -0.0197 },
    { -0.0494, 0.204, 0.0, 1.73 * DRC_L, -0.82 * DRC_S, 0.208, -0.068, 0.0345 },
    { 0.0345, -0.068, 0.208, -0.82 * DRC_S, 1.73 * DRC_L, 0.0, 0.204, -0.0494 },
    { -0.0197, 0.045, -0.07, 0.208, -0.81 * DRC_S, 1.73 * DRC_L, -0.81 * DRC_S, 0.177 },
    { 0.0075, -0.0235, 0.045, -0.068, 0.204, 0.0, 1.83 * DRC_L, -0.71 * DRC_S },
    { -0.00217, 0.0075, -0.0197, 0.0345, -0.0494, 0.177, -0.71 * DRC_S, 1.5 },
};

/* f64::round: half away from zero. |x| is far below 2^52, so x - trunc(x) is exact. */
static int32_t round_away(double x)
{
    int32_t t = (int32_t)x;
    double frac = x - (double)t;
    if (frac >= 0.5) return t + 1;
    if (frac <= -0.5) return t - 1;
    return t;
}

void scq_eq_apply_drc(const int16_t *in, int16_t *out, unsigned bands, int16_t min, int16_t max)
{
    double adj[8];
    for (unsigned j = 0; j < 8; j++) adj[j] = (double)in[j] / 10.0;
    double lows = adj[2] * 0.81 * DRC_S;
    double highs = adj[5] * 0.81 * DRC_S;
    for (unsigned i = 0; i < 8; i++) {
        double acc = 0.0;
        for (unsigned j = 0; j < 8; j++) {
            if ((i == 1 || i == 3) && j == 2) acc = acc - lows;
            else if ((i == 4 || i == 6) && j == 5) acc = acc - highs;
            else acc = acc + adj[j] * k_drc[i][j];
        }
        int32_t v = round_away((acc / 10.0) * 10.0);
        if (v < min) v = min;
        if (v > max) v = max;
        if (i < bands) out[i] = (int16_t)v;
    }
    for (unsigned i = 8; i < bands; i++) {          /* BAND_DEFAULTS: 0, -120, then 0 */
        int v = i == 9 ? -120 : 0;
        if (v < min) v = min;
        if (v > max) v = max;
        out[i] = (int16_t)v;
    }
}

