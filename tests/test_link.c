/*
 * Host test of the Soundcore conversation (proto/scq_link.c) over a fake serial pipe, against a
 * responder that answers the state request with a real P40i state packet from OpenSCQ30's tests.
 * The transport below it (SDP, RFCOMM) is tested in NanoApps (tools/test_bt_link.c).
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "scq_link.h"
#include "fixtures_a3955.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)
#define CHECK_EQ(a, b) do { long _a = (long)(a), _b = (long)(b); if (_a != _b) { \
    printf("FAIL %s:%d: %s == %ld, expected %ld\n", __FILE__, __LINE__, #a, _a, _b); failures++; } } while (0)

static struct {
    int silent;             /* never answer */
    int drop_first_set;     /* ignore the first set request (forces a resend) */
    int busy_writes;        /* the pipe refuses this many writes (link out of credits) */
    uint8_t to_app[8192];   /* bytes waiting for read() */
    unsigned to_app_len;
    unsigned requests, sets_seen, writes;
    uint8_t last_cmd[2];
} H;

static void hs_send(uint8_t c0, uint8_t c1, const uint8_t *body, unsigned n)
{
    unsigned total = SCQ_HDR_LEN + n + 1;
    uint8_t *p = H.to_app + H.to_app_len;
    p[0] = 0x09; p[1] = 0xff; p[2] = 0; p[3] = 0; p[4] = 1;
    p[5] = c0; p[6] = c1; p[7] = (uint8_t)total; p[8] = (uint8_t)(total >> 8);
    if (n) memcpy(p + 9, body, n);
    p[total - 1] = scq_checksum(p, total - 1);
    H.to_app_len += total;
}

static int pipe_write(void *ctx, const uint8_t *d, unsigned n)
{
    (void)ctx;
    if (H.busy_writes > 0) { H.busy_writes--; return -2; }
    H.writes++;
    /* one message = one whole Soundcore packet */
    CHECK(n >= SCQ_HDR_LEN + 1);
    CHECK_EQ(d[0], 0x08);
    CHECK_EQ(d[1], 0xee);
    CHECK_EQ(d[7] | (d[8] << 8), n);
    CHECK_EQ(scq_checksum(d, n - 1), d[n - 1]);
    H.requests++;
    H.last_cmd[0] = d[5]; H.last_cmd[1] = d[6];
    if (H.silent) return 0;
    if (d[5] == 0x01 && d[6] == 0x01) { hs_send(0x01, 0x01, fx0, sizeof fx0); return 0; }
    H.sets_seen++;
    if (H.drop_first_set && H.sets_seen == 1) return 0;
    hs_send(d[5], d[6], 0, 0);                                   /* ack */
    if (d[5] == 0x06 && d[6] == 0x81) hs_send(0x06, 0x01, d + SCQ_HDR_LEN, 7);
    return 0;
}

static int pipe_read(void *ctx, uint8_t *p, unsigned cap)
{
    (void)ctx;
    unsigned n = H.to_app_len < cap ? H.to_app_len : cap;
    if (n > 37) n = 37;                                          /* arrive in odd pieces */
    memcpy(p, H.to_app, n);
    memmove(H.to_app, H.to_app + n, H.to_app_len - n);
    H.to_app_len -= n;
    return (int)n;
}

static scq_link_t L;
static uint32_t now;

static void reset_world(void)
{
    memset(&H, 0, sizeof H);
    scq_pipe_t p = { pipe_write, pipe_read, 0 };
    scq_link_init(&L, &p);
    now = 1000;
}

static void run(unsigned ms)
{
    for (unsigned t = 0; t < ms; t += 10) { now += 10; scq_link_poll(&L, now); }
}

static void test_happy_path(void)
{
    reset_world();
    uint8_t pkt[256];
    unsigned n = scq_build_set_flag(pkt, sizeof pkt, SCQ_CMD_SET_TOUCH_TONE, 1);
    CHECK_EQ(scq_link_submit(&L, pkt, n), -1);                   /* not started */
    scq_link_start(&L, now);
    CHECK_EQ(scq_link_submit(&L, pkt, n), -1);                   /* no state yet */
    run(300);
    CHECK(L.state.valid);
    CHECK_EQ(L.state.eq_preset, 8);
    CHECK_EQ(L.state.sm.ambient, SCQ_AMBIENT_NC);

    scq_sound_modes_t sm = L.state.sm;
    sm.ambient = SCQ_AMBIENT_TRANSPARENCY;
    n = scq_build_set_sound_modes(pkt, sizeof pkt, &sm);
    CHECK_EQ(scq_link_submit(&L, pkt, n), 0);
    run(300);
    CHECK_EQ(H.last_cmd[0], 0x06);
    CHECK_EQ(H.last_cmd[1], 0x81);
    CHECK_EQ(L.state.sm.ambient, SCQ_AMBIENT_TRANSPARENCY);

    n = scq_build_set_preset(pkt, sizeof pkt, &L.state, 17);
    CHECK_EQ(scq_link_submit(&L, pkt, n), 0);
    for (int i = 0; i < 5; i++) {
        uint8_t t[16];
        unsigned tn = scq_build_set_flag(t, sizeof t, SCQ_CMD_SET_TOUCH_TONE, i & 1);
        CHECK_EQ(scq_link_submit(&L, t, tn), 0);
    }
    run(1000);
    CHECK_EQ(scq_link_queued(&L), 0);
    CHECK_EQ(L.req_failures, 0);
    CHECK_EQ(L.state.eq_preset, 17);
    CHECK_EQ(L.state.touch_tone, 0);
}

static void test_resend(void)
{
    reset_world();
    H.drop_first_set = 1;
    scq_link_start(&L, now);
    run(300);
    uint8_t t[16];
    unsigned tn = scq_build_set_flag(t, sizeof t, SCQ_CMD_SET_LOW_BATTERY, 0);
    CHECK_EQ(scq_link_submit(&L, t, tn), 0);
    run(2000);
    CHECK_EQ(scq_link_queued(&L), 0);
    CHECK_EQ(L.req_failures, 0);
    CHECK_EQ(H.sets_seen, 2);                /* sent, ignored, resent after 500 ms, acknowledged */
    CHECK_EQ(L.state.low_battery_prompt, 0);
}

static void test_silent(void)
{
    reset_world();
    H.silent = 1;
    scq_link_start(&L, now);
    run(6000);
    CHECK(L.no_response);
    CHECK_EQ(H.requests, 3);                 /* OpenSCQ30's three attempts */
}

static void test_unanswered_set_rerequests_state(void)
{
    reset_world();
    scq_link_start(&L, now);
    run(300);
    H.silent = 1;
    uint8_t t[16];
    unsigned tn = scq_build_set_flag(t, sizeof t, SCQ_CMD_SET_TOUCH_TONE, 0);
    CHECK_EQ(scq_link_submit(&L, t, tn), 0);
    run(3500);
    CHECK_EQ(L.req_failures, 1);
    CHECK_EQ(H.last_cmd[0], 0x01);           /* then asks for the state again */
    CHECK_EQ(H.last_cmd[1], 0x01);
    CHECK(!L.no_response);                   /* the state was known: not "no response" */
}

static void test_busy_pipe(void)
{
    reset_world();
    H.busy_writes = 5;                       /* out of credits for a while */
    scq_link_start(&L, now);
    run(500);
    CHECK(L.state.valid);
    CHECK_EQ(H.requests, 1);                 /* a refused write is not an attempt */
}

static void test_stuck_pipe(void)
{
    reset_world();
    H.busy_writes = 1000000;                 /* the link never takes another write */
    scq_link_start(&L, now);
    run(SCQ_STALL_MS - 100);
    CHECK(!L.stalled);
    run(200);
    CHECK(L.stalled);
    CHECK(!L.no_response);
    H.busy_writes = 0;                       /* a new link: starts clean */
    scq_link_start(&L, now);
    CHECK(!L.stalled);
    run(500);
    CHECK(L.state.valid);
}

int main(void)
{
    test_happy_path();
    test_resend();
    test_silent();
    test_unanswered_set_rerequests_state();
    test_busy_pipe();
    test_stuck_pipe();
    if (failures) { printf("%d check(s) failed\n", failures); return 1; }
    printf("test_link: all passed\n");
    return 0;
}
