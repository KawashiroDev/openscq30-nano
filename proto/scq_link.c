/*
 * scq_link.c — see scq_link.h.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "scq_link.h"

#define ACK_STEP_MS  500u     /* OpenSCQ30: wait 500 * attempt ms */
#define ACK_TRIES    3u

static void zero(void *p, unsigned n) { uint8_t *b = (uint8_t *)p; for (unsigned i = 0; i < n; i++) b[i] = 0; }
static void copy(void *d, const void *s, unsigned n)
{
    uint8_t *dd = (uint8_t *)d; const uint8_t *ss = (const uint8_t *)s;
    for (unsigned i = 0; i < n; i++) dd[i] = ss[i];
}

static int is_state_req(const uint8_t *p) { return p[5] == 0x01 && p[6] == 0x01; }

static int enqueue(scq_link_t *l, const uint8_t *pkt, unsigned len)
{
    if (len < SCQ_HDR_LEN + 1u || len > SCQ_OUT_MAX) return -1;
    if (l->out_w - l->out_r >= SCQ_OUT_SLOTS) return -1;
    unsigned slot = l->out_w % SCQ_OUT_SLOTS;
    copy(l->out[slot].data, pkt, len);
    l->out[slot].len = (uint16_t)len;
    l->out_w++;
    return 0;
}

static void request_state(scq_link_t *l)
{
    for (unsigned i = l->out_r; i != l->out_w; i++)
        if (is_state_req(l->out[i % SCQ_OUT_SLOTS].data)) return;
    uint8_t b[16];
    unsigned n = scq_build_request_state(b, sizeof b);
    enqueue(l, b, n);
}

static void handle_packet(scq_link_t *l, const scq_packet_t *pkt)
{
    l->rx_packets++;
    if (scq_apply_packet(&l->state, pkt)) l->state_seq++;
    if (l->out_r != l->out_w && l->out_tries) {
        const uint8_t *o = l->out[l->out_r % SCQ_OUT_SLOTS].data;
        unsigned len = l->out[l->out_r % SCQ_OUT_SLOTS].len;
        if (o[5] == pkt->cmd0 && o[6] == pkt->cmd1) {
            scq_apply_sent(&l->state, o, len);
            l->state_seq++;
            l->acks++;
            l->out_r++;
            l->out_tries = 0;
        }
    }
}

static void pump(scq_link_t *l, uint32_t now)
{
    while (l->out_r != l->out_w) {
        unsigned slot = l->out_r % SCQ_OUT_SLOTS;
        const uint8_t *o = l->out[slot].data;
        if (l->out_tries && (uint32_t)(now - l->out_t) < ACK_STEP_MS * l->out_tries) return;
        if (l->out_tries >= ACK_TRIES) {
            int was_state = is_state_req(o);
            l->req_failures++;
            l->last_fail_cmd[0] = o[5];
            l->last_fail_cmd[1] = o[6];
            l->out_r++;
            l->out_tries = 0;
            if (was_state && !l->state.valid) { l->no_response = 1; l->out_r = l->out_w; return; }
            if (!was_state) request_state(l);
            continue;
        }
        if (l->pipe.write(l->pipe.ctx, o, l->out[slot].len) != 0) {      /* try again next poll */
            if (!l->blocked) { l->blocked = 1; l->blocked_t = now; }
            else if ((uint32_t)(now - l->blocked_t) >= SCQ_STALL_MS) l->stalled = 1;
            return;
        }
        l->blocked = 0;
        l->out_tries++;
        l->out_t = now;
        return;
    }
}

void scq_link_init(scq_link_t *l, const scq_pipe_t *pipe)
{
    zero(l, sizeof *l);
    l->pipe = *pipe;
    scq_rx_reset(&l->rx);
}

void scq_link_start(scq_link_t *l, uint32_t now)
{
    (void)now;
    l->active = 1;
    l->no_response = 0;
    l->stalled = 0;
    l->blocked = 0;
    l->out_r = l->out_w = 0;
    l->out_tries = 0;
    scq_rx_reset(&l->rx);
    request_state(l);
}

void scq_link_stop(scq_link_t *l)
{
    l->active = 0;
    l->out_r = l->out_w = 0;
    l->out_tries = 0;
}

void scq_link_poll(scq_link_t *l, uint32_t now)
{
    if (!l->active) return;
    uint8_t buf[256];
    scq_packet_t pkt;
    int n;
    while ((n = l->pipe.read(l->pipe.ctx, buf, sizeof buf)) > 0) {
        const uint8_t *p = buf;
        unsigned left = (unsigned)n;
        while (left) {
            unsigned took = scq_rx_push(&l->rx, p, left);
            p += took; left -= took;
            while (scq_rx_next(&l->rx, &pkt)) handle_packet(l, &pkt);
            if (!took) break;
        }
    }
    pump(l, now);
}

int scq_link_submit(scq_link_t *l, const uint8_t *pkt, unsigned len)
{
    if (!l->active || !l->state.valid) return -1;
    return enqueue(l, pkt, len);
}

unsigned scq_link_queued(const scq_link_t *l) { return l->out_w - l->out_r; }
