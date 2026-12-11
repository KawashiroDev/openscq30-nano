/*
 * scq_link.h — the Soundcore conversation over an open serial link (NanoApps' hb_bt.h on the nano).
 *
 * Once the link is open: request the state (and what else the model asks for), then carry set-requests
 * with OpenSCQ30's ack/retry rule:
 * resend after 500, 1000, 1500 ms until a packet with the same command returns. A request that never
 * gets an answer is dropped and the state asked for again (we no longer know what the headset did).
 *
 * Pure logic over a two-function pipe (scq_pipe_t), so it runs on a desktop against a simulated
 * headset (tests/test_link.c). Drive it from one thread with scq_link_poll().
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef SCQ_LINK_H
#define SCQ_LINK_H

#include <stdint.h>
#include "scq_device.h"

typedef struct {
    int (*write)(void *ctx, const uint8_t *p, unsigned n);   /* one message; 0 sent/queued, else try later */
    int (*read)(void *ctx, uint8_t *p, unsigned cap);        /* received bytes, 0 when none */
    void *ctx;
} scq_pipe_t;

#define SCQ_OUT_SLOTS   12u
#define SCQ_OUT_MAX     256u
#define SCQ_STALL_MS    4000u

typedef struct {
    scq_pipe_t pipe;
    uint8_t active;             /* scq_link_start() called and not stopped */
    uint8_t no_response;        /* the state request went unanswered three times: not a Soundcore device? */
    uint8_t stalled;            /* the pipe has refused every write for SCQ_STALL_MS: the link is stuck */
    uint8_t mismatch;           /* a state packet came that does not fit the model: another model? */
    uint8_t blocked;            /* the last write was refused, since blocked_t */
    uint32_t blocked_t;
    scq_rx_t rx;

    /* outbound Soundcore packets: queue; [out_r] is in flight when out_tries > 0 */
    struct { uint8_t data[SCQ_OUT_MAX]; uint16_t len; } out[SCQ_OUT_SLOTS];
    unsigned out_r, out_w;
    unsigned out_tries;
    uint32_t out_t;

    scq_dev_t dev;              /* the headset as last heard (and as changed since) */
    uint32_t state_seq;         /* bumped whenever dev changes */

    /* diagnostics */
    unsigned rx_packets, acks, req_failures;
    uint8_t last_fail_cmd[2];
} scq_link_t;

void scq_link_init(scq_link_t *l, const scq_pipe_t *pipe, const scq_model_t *model);
/* Talk to another model: forgets the state (call before scq_link_start). */
void scq_link_set_model(scq_link_t *l, const scq_model_t *model);
/* The pipe just opened: forget the queue and ask for the state. Keeps the last known state. */
void scq_link_start(scq_link_t *l, uint32_t now);
/* The pipe closed. */
void scq_link_stop(scq_link_t *l);
void scq_link_poll(scq_link_t *l, uint32_t now);
/* Queue outbound Soundcore packets (complete, back to back as scq_dev_set builds them): all or none.
 * 0 queued, -1 full / too big / inactive / no state yet. */
int scq_link_submit(scq_link_t *l, const uint8_t *pkts, unsigned len);
unsigned scq_link_queued(const scq_link_t *l);

#endif
