/*
 * Host test of the Soundcore conversation (proto/scq_link.c) over a fake serial pipe, against a
 * responder that answers the state request with a real P40i state packet from OpenSCQ30's tests
 * (or, for models that ask for more, answers those requests too).
 * The transport below it (SDP, RFCOMM) is tested in NanoApps (tools/test_bt_link.c).
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "scq_link.h"
#include "fixtures_a3955.h"
#include "test_cases.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)
#define CHECK_EQ(a, b) do { long _a = (long)(a), _b = (long)(b); if (_a != _b) { \
    printf("FAIL %s:%d: %s == %ld, expected %ld\n", __FILE__, __LINE__, #a, _a, _b); failures++; } } while (0)

static struct {
    int silent;             /* never answer */
    int drop_first_set;     /* ignore the first set request (forces a resend) */
    int busy_writes;        /* the pipe refuses this many writes (link out of credits) */
    int no_checksum;        /* an a3116: packets end without a checksum byte */
    const tc_case_t *state; /* answer requests from an OpenSCQ30 test case instead of fx0 */
    uint8_t to_app[8192];   /* bytes waiting for read() */
    unsigned to_app_len;
    unsigned requests, sets_seen, writes;
    uint8_t last_cmd[2];
} H;

static void hs_send(uint8_t c0, uint8_t c1, const uint8_t *body, unsigned n)
{
    unsigned total = SCQ_HDR_LEN + n + (H.no_checksum ? 0u : 1u);
    uint8_t *p = H.to_app + H.to_app_len;
    p[0] = 0x09; p[1] = 0xff; p[2] = 0; p[3] = 0; p[4] = 1;
    p[5] = c0; p[6] = c1; p[7] = (uint8_t)total; p[8] = (uint8_t)(total >> 8);
    if (n) memcpy(p + 9, body, n);
    if (!H.no_checksum) p[total - 1] = scq_checksum(p, total - 1);
    H.to_app_len += total;
}

/* 0x01 0x05: left firmware, right firmware, serial number */
static const uint8_t serial[26] = "01.2302.343951ABCDEF012345";

static int pipe_write(void *ctx, const uint8_t *d, unsigned n)
{
    (void)ctx;
    if (H.busy_writes > 0) { H.busy_writes--; return -2; }
    H.writes++;
    /* one message = one whole Soundcore packet */
    unsigned ck = H.no_checksum ? 0u : 1u;
    CHECK(n >= SCQ_HDR_LEN + ck);
    CHECK_EQ(d[0], 0x08);
    CHECK_EQ(d[1], 0xee);
    CHECK_EQ(d[7] | (d[8] << 8), n);
    if (ck) CHECK_EQ(scq_checksum(d, n - 1), d[n - 1]);
    H.requests++;
    H.last_cmd[0] = d[5]; H.last_cmd[1] = d[6];
    if (H.silent) return 0;
    if (H.state && n == SCQ_HDR_LEN + ck) {                    /* a request: answer from the case */
        for (unsigned i = 0; i < H.state->n_resp; i++)
            if (H.state->resp[i].c0 == d[5] && H.state->resp[i].c1 == d[6]) {
                hs_send(d[5], d[6], H.state->resp[i].data, H.state->resp[i].len);
                return 0;
            }
    }
    if (d[5] == 0x01 && d[6] == 0x01) { hs_send(0x01, 0x01, fx0, sizeof fx0); return 0; }
    if (d[5] == 0x01 && d[6] == 0x05) { hs_send(0x01, 0x05, serial, sizeof serial); return 0; }
    if (d[5] == 0x01 && d[6] == 0x7f) { hs_send(0x01, 0x7f, (const uint8_t *)"\1", 1); return 0; }
    H.sets_seen++;
    if (H.drop_first_set && H.sets_seen == 1) return 0;
    hs_send(d[5], d[6], 0, 0);                                   /* ack */
    if (d[5] == 0x06 && d[6] == 0x81) hs_send(0x06, 0x01, d + SCQ_HDR_LEN, n - SCQ_HDR_LEN - ck);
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
    scq_link_init(&L, &p, scq_model_by_code("A3955"));
    now = 1000;
}

static void run(unsigned ms)
{
    for (unsigned t = 0; t < ms; t += 10) { now += 10; scq_link_poll(&L, now); }
}

static const scq_setting_t *S(const char *id)
{
    const scq_setting_t *s = scq_dev_setting(&L.dev, id);
    CHECK(s != 0);
    return s;
}

/* Change one setting as the app does: build, queue, then show the change. */
static int set(const char *id, int value)
{
    uint8_t out[1024];
    scq_change_t ch = { S(id), value, 0 };
    unsigned n = scq_dev_set(&L.dev, &ch, 1, out, sizeof out);
    if (!n) return -2;
    int r = scq_link_submit(&L, out, n);
    if (r == 0) { scq_dev_commit(&L.dev, &ch, 1); L.state_seq++; }
    return r;
}

static int get(const char *id) { return scq_dev_get(&L.dev, S(id)); }

static void test_happy_path(void)
{
    reset_world();
    uint8_t pkt[32];
    unsigned n = scq_encode(pkt, sizeof pkt, 0x01, 0x83, (const uint8_t *)"\1", 1, 1);
    CHECK_EQ(scq_link_submit(&L, pkt, n), -1);                   /* not started */
    scq_link_start(&L, now);
    CHECK_EQ(scq_link_submit(&L, pkt, n), -1);                   /* no state yet */
    run(300);
    CHECK(L.dev.valid);
    CHECK_EQ(H.requests, 1);                                     /* the P40i needs only the state */
    CHECK_EQ(get("PresetEqualizerProfile") >= 0, 1);
    CHECK_EQ(get("AmbientSoundMode"), 0);                        /* option 0: noise canceling */

    CHECK_EQ(set("AmbientSoundMode", 2), 0);                     /* transparency */
    run(300);
    CHECK_EQ(H.last_cmd[0], 0x06);
    CHECK_EQ(H.last_cmd[1], 0x81);
    CHECK_EQ(get("AmbientSoundMode"), 2);

    CHECK_EQ(set("PresetEqualizerProfile", 3), 0);
    int tone = get("TouchTone");
    CHECK_EQ(set("TouchTone", tone), -2);                       /* no change: nothing to send */
    for (int i = 0; i < 5; i++) { tone = !tone; CHECK_EQ(set("TouchTone", tone), 0); }
    run(1000);
    CHECK_EQ(scq_link_queued(&L), 0);
    CHECK_EQ(L.req_failures, 0);
    CHECK_EQ(get("PresetEqualizerProfile"), 3);
    CHECK_EQ(get("TouchTone"), tone);
}

static void test_steps_queue_together(void)
{
    reset_world();
    scq_link_start(&L, now);
    run(300);
    CHECK_EQ(get("AmbientSoundMode"), 0);
    CHECK_EQ(set("AmbientSoundMode", 2), 0);                     /* transparency */
    run(300);
    unsigned before = H.sets_seen;
    /* manual strength from transparency: into noise canceling, manual, then the strength */
    const scq_setting_t *nc = S("NoiseCancelingMode");
    uint8_t out[1024];
    scq_change_t ch[3] = { { S("AmbientSoundMode"), 0, 0 }, { nc, 2, 0 }, { S("ManualNoiseCanceling"), 2, 0 } };
    unsigned n = scq_dev_set(&L.dev, ch, 3, out, sizeof out);
    unsigned count = 0;
    for (unsigned at = 0, k; at < n && (k = scq_packet_len(out + at, n - at)); at += k) count++;
    CHECK(count >= 2);
    CHECK_EQ(scq_link_submit(&L, out, n), 0);
    scq_dev_commit(&L.dev, ch, 3);
    run(2000);
    CHECK_EQ(H.sets_seen - before, count);
    CHECK_EQ(L.req_failures, 0);
    CHECK_EQ(get("ManualNoiseCanceling"), 2);
}

static void test_resend(void)
{
    reset_world();
    H.drop_first_set = 1;
    scq_link_start(&L, now);
    run(300);
    CHECK_EQ(set("LowBatteryPrompt", 0), 0);
    run(2000);
    CHECK_EQ(scq_link_queued(&L), 0);
    CHECK_EQ(L.req_failures, 0);
    CHECK_EQ(H.sets_seen, 2);                /* sent, ignored, resent after 500 ms, acknowledged */
    CHECK_EQ(get("LowBatteryPrompt"), 0);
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
    CHECK_EQ(set("TouchTone", !get("TouchTone")), 0);
    run(3500);
    CHECK_EQ(L.req_failures, 1);
    CHECK_EQ(H.last_cmd[0], 0x01);           /* then asks for the state again */
    CHECK_EQ(H.last_cmd[1], 0x01);
    CHECK(!L.no_response);                   /* the state was known: not "no response" */
}

static void test_extra_requests(void)
{
    /* A3951 keeps its firmware, serial and LDAC outside the state packet: asked for after it.
     * The responder's state packet is a P40i's, so only check what the requests bring. */
    reset_world();
    scq_link_set_model(&L, scq_model_by_code("A3951"));
    scq_link_start(&L, now);
    run(1500);
    CHECK_EQ(H.requests, 3);
    CHECK_EQ(L.req_failures, 0);
}

static const tc_case_t *case_for(const char *model)
{
    for (unsigned i = 0; i < tc_case_count; i++)
        if (!strcmp(tc_cases[i].model, model) && tc_cases[i].n_resp) return &tc_cases[i];
    return 0;
}

static void test_no_checksum(void)
{
    /* Motion+ (A3116): packets carry no checksum, so a request is just the 9 header bytes */
    reset_world();
    H.no_checksum = 1;
    H.state = case_for("A3116");
    CHECK(H.state != 0);
    scq_link_set_model(&L, scq_model_by_code("A3116"));
    scq_link_start(&L, now);
    run(1000);
    CHECK(L.dev.valid);
    CHECK_EQ(H.requests, 2);                 /* the state, then the voice prompt (MF_ASK_VOICE) */
    CHECK_EQ(L.req_failures, 0);
    const scq_setting_t *s = scq_dev_setting(&L.dev, "VoicePrompt");
    CHECK(s != 0);
    if (s) {
        int v = scq_dev_get(&L.dev, s);
        CHECK_EQ(set("VoicePrompt", !v), 0);
        run(1000);
        CHECK_EQ(H.sets_seen, 1);
        CHECK_EQ(get("VoicePrompt"), !v);
    }
}

static void test_wrong_model(void)
{
    /* a P40i's state packet does not fit a Liberty 4's layout: the app should offer the picker */
    reset_world();
    scq_link_set_model(&L, scq_model_by_code("A3953"));
    scq_link_start(&L, now);
    run(500);
    CHECK(!L.dev.valid);
    CHECK(L.mismatch);
    CHECK(!L.no_response);
    scq_link_set_model(&L, scq_model_by_code("A3955"));
    scq_link_start(&L, now);
    CHECK(!L.mismatch);
    run(500);
    CHECK(L.dev.valid);
}

static void test_busy_pipe(void)
{
    reset_world();
    H.busy_writes = 5;                       /* out of credits for a while */
    scq_link_start(&L, now);
    run(500);
    CHECK(L.dev.valid);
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
    CHECK(L.dev.valid);
}

int main(void)
{
    test_happy_path();
    test_steps_queue_together();
    test_resend();
    test_silent();
    test_unanswered_set_rerequests_state();
    test_extra_requests();
    test_wrong_model();
    test_no_checksum();
    test_busy_pipe();
    test_stuck_pipe();
    if (failures) { printf("%d check(s) failed\n", failures); return 1; }
    printf("test_link: all passed\n");
    return 0;
}
