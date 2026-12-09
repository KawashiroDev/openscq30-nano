/*
 * scq_proto.c — Soundcore P40i (A3955) protocol. See scq_proto.h for provenance.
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

static void mzero(void *d, unsigned n)
{
    uint8_t *dd = (uint8_t *)d;
    for (unsigned i = 0; i < n; i++) dd[i] = 0;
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
                    const uint8_t *body, unsigned body_len)
{
    unsigned total = SCQ_HDR_LEN + body_len + 1u;
    if (total > cap || total > 0xffffu) return 0;
    mcopy(out, k_out_hdr, 5);
    out[5] = c0;
    out[6] = c1;
    out[7] = (uint8_t)(total & 0xffu);
    out[8] = (uint8_t)(total >> 8);
    if (body_len) mcopy(out + SCQ_HDR_LEN, body, body_len);
    out[total - 1u] = scq_checksum(out, total - 1u);
    return total;
}

void scq_rx_reset(scq_rx_t *rx)
{
    rx->len = 0;
    rx->consumed = 0;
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
        if (total < SCQ_HDR_LEN + 1u || total > SCQ_MAX_PACKET || total > sizeof rx->buf) {
            rx->consumed++; rx->dropped++;
            continue;
        }
        if (avail < total) return 0;
        if (scq_checksum(p, total - 1u) != p[total - 1u]) {
            rx->bad_checksum++;
            rx->consumed++; rx->dropped++;
            continue;
        }
        pkt->cmd0 = p[5];
        pkt->cmd1 = p[6];
        pkt->body = p + SCQ_HDR_LEN;
        pkt->body_len = total - SCQ_HDR_LEN - 1u;
        rx->consumed += total;
        return 1;
    }
}

/* ---- sound modes -------------------------------------------------------------------------- */
void scq_sound_modes_parse(scq_sound_modes_t *sm, const uint8_t b[7])
{
    sm->ambient = b[0];
    sm->manual_level = (uint8_t)(b[1] >> 4);
    if (sm->manual_level < 1) sm->manual_level = 1;          /* ManualNoiseCanceling::new clamps 1..5 */
    if (sm->manual_level > 5) sm->manual_level = 5;
    sm->adaptive = (uint8_t)(b[1] & 0x0f);
    if (sm->adaptive < SCQ_ADAPTIVE_WEAK || sm->adaptive > SCQ_ADAPTIVE_STRONG)
        sm->adaptive = SCQ_ADAPTIVE_WEAK;                     /* from_repr(..).unwrap_or_default() */
    sm->transparency = b[2];
    sm->nc_mode = b[3];
    sm->wind = b[4];
    sm->adaptive_sens = b[5];
    sm->scene = b[6];
}

void scq_sound_modes_bytes(const scq_sound_modes_t *sm, uint8_t out[7])
{
    out[0] = sm->ambient;
    out[1] = (uint8_t)((sm->manual_level << 4) | (sm->adaptive & 0x0f));
    out[2] = sm->transparency;
    out[3] = sm->nc_mode;
    out[4] = (uint8_t)(sm->wind & 3u);          /* WindNoise::byte(): suppression | detected << 1 */
    out[5] = sm->adaptive_sens;
    out[6] = sm->scene;
}

/* ---- state packet ------------------------------------------------------------------------- */
/* Offsets in the 0x01 0x01 body, verified against the packets in OpenSCQ30's a3955 tests. */
#define OFF_TWS        0
#define OFF_BATT       2
#define OFF_FW         6
#define OFF_SERIAL     16
#define OFF_CASE       37
#define OFF_EQ         38
#define OFF_HEARID_ST  60
#define OFF_HEARID     61
#define OFF_BUTTONS    110
#define OFF_CYCLE      118
#define OFF_SOUND      119
#define OFF_ANC_PERS   132
#define OFF_TOUCH      134
#define OFF_DUAL       135
#define OFF_LIMIT      136
#define OFF_APO        139
#define OFF_LOWBATT    142
#define STATE_MIN_LEN  143u

static void take_fw(char out[6], const uint8_t *p)
{
    int all0 = 1, allff = 1;
    for (unsigned i = 0; i < 5; i++) { if (p[i]) all0 = 0; if (p[i] != 0xff) allff = 0; }
    if (all0 || allff) { out[0] = 0; return; }
    for (unsigned i = 0; i < 5; i++) out[i] = (p[i] >= 0x20 && p[i] < 0x7f) ? (char)p[i] : '?';
    out[5] = 0;
}

static int16_t vol_from_byte(uint8_t b) { return (int16_t)((int)b + SCQ_EQ_MIN); }

static uint8_t vol_to_byte(int v)
{
    if (v < SCQ_EQ_MIN) v = SCQ_EQ_MIN;
    if (v > SCQ_EQ_MAX) v = SCQ_EQ_MAX;
    return (uint8_t)(v - SCQ_EQ_MIN);
}

int scq_parse_state(scq_state_t *st, const uint8_t *b, unsigned len)
{
    if (len < STATE_MIN_LEN) return 0;
    uint8_t immersive = st->valid ? st->immersive : SCQ_IMMERSIVE_OFF;
    mzero(st, sizeof *st);

    st->host_device = b[OFF_TWS];
    st->tws_connected = b[OFF_TWS + 1] ? 1 : 0;
    st->batt_l = b[OFF_BATT];
    st->batt_r = b[OFF_BATT + 1];
    st->chg_l = b[OFF_BATT + 2] ? 1 : 0;
    st->chg_r = b[OFF_BATT + 3] ? 1 : 0;
    take_fw(st->fw_l, b + OFF_FW);
    take_fw(st->fw_r, b + OFF_FW + 5);
    for (unsigned i = 0; i < 16; i++) {
        uint8_t c = b[OFF_SERIAL + i];
        st->serial[i] = (c >= 0x20 && c < 0x7f) ? (char)c : '?';
    }
    st->serial[16] = 0;
    st->batt_case = b[OFF_CASE];

    st->eq_preset = (uint16_t)(b[OFF_EQ] | (b[OFF_EQ + 1] << 8));
    for (unsigned c = 0; c < SCQ_EQ_CHANNELS; c++) {
        const uint8_t *v = b + OFF_EQ + 2 + c * SCQ_EQ_BANDS;
        st->eq_present[c] = v[0] != 0xff;
        for (unsigned i = 0; i < SCQ_EQ_BANDS; i++) {
            int x = st->eq_present[c] ? vol_from_byte(v[i]) : 0;
            if (x > SCQ_EQ_MAX) x = SCQ_EQ_MAX;
            st->eq[c][i] = (int16_t)x;
        }
    }

    st->hear_id_initialized = b[OFF_HEARID_ST] != 0xff;
    if (st->hear_id_initialized) {
        mcopy(st->hear_id_raw, b + OFF_HEARID, sizeof st->hear_id_raw);
    } else {
        /* state_update.rs: an uninitialised HearID is replaced by an empty one (not enabled, no
         * volumes, time 0, type Initial, genre 0) - and that is what the set packet sends back. */
        mzero(st->hear_id_raw, sizeof st->hear_id_raw);
        for (unsigned i = 1; i < 21; i++) st->hear_id_raw[i] = 0xff;
        for (unsigned i = 26; i < 46; i++) st->hear_id_raw[i] = 0xff;
    }
    mcopy(st->buttons, b + OFF_BUTTONS, sizeof st->buttons);
    st->mode_cycle = b[OFF_CYCLE];
    scq_sound_modes_parse(&st->sm, b + OFF_SOUND);
    st->anc_personal = b[OFF_ANC_PERS] ? 1 : 0;
    st->touch_tone = b[OFF_TOUCH] ? 1 : 0;
    st->dual_connections = b[OFF_DUAL] ? 1 : 0;
    st->limit_enabled = b[OFF_LIMIT] ? 1 : 0;
    st->limit_db = b[OFF_LIMIT + 1];
    st->limit_refresh = b[OFF_LIMIT + 2];
    st->apo_enabled = b[OFF_APO] ? 1 : 0;
    st->apo_index = b[OFF_APO + 1];
    st->low_battery_prompt = b[OFF_LOWBATT] ? 1 : 0;
    st->immersive = immersive;
    st->valid = 1;
    return 1;
}

int scq_apply_packet(scq_state_t *st, const scq_packet_t *pkt)
{
    const uint8_t *b = pkt->body;
    unsigned n = pkt->body_len;
    unsigned cmd = ((unsigned)pkt->cmd0 << 8) | pkt->cmd1;
    switch (cmd) {
    case 0x0101:
        return scq_parse_state(st, b, n);
    case 0x0601:
        if (n < 7 || !st->valid) return 0;
        scq_sound_modes_parse(&st->sm, b);
        return 1;
    case 0x0103:
        if (n < 2 || !st->valid) return 0;
        st->batt_l = b[0];
        st->batt_r = b[1];
        return 1;
    case 0x0104:
        if (n < 2 || !st->valid) return 0;
        st->chg_l = b[0] ? 1 : 0;
        st->chg_r = b[1] ? 1 : 0;
        return 1;
    case 0x0102:
        if (n < 2 || !st->valid) return 0;
        st->host_device = b[0];
        st->tws_connected = b[1] ? 1 : 0;
        return 1;
    default:
        return 0;
    }
}

/* ---- equalizer ---------------------------------------------------------------------------- */
#define P(name, id, a, b, c, d, e, f, g, h) { name, id, { a, b, c, d, e, f, g, h, 0, -120 } }
const scq_eq_preset_t scq_eq_presets[SCQ_EQ_PRESET_COUNT] = {
    P("Soundcore Signature", 0,    0,   0,   0,   0,   0,   0,   0,   0),
    P("Acoustic",            1,   40,  10,  20,  20,  40,  40,  40,  20),
    P("Bass Booster",        2,   40,  30,  10,   0,   0,   0,   0,   0),
    P("Bass Reducer",        3,  -40, -30, -10,   0,   0,   0,   0,   0),
    P("Classical",           4,   30,  30, -20, -20,   0,  20,  30,  40),
    P("Podcast",             5,  -30,  20,  40,  40,  30,  20,   0, -20),
    P("Dance",               6,   20, -30, -10,  10,  20,  20,  10, -30),
    P("Deep",                7,   20,  10,  30,  30,  20, -20, -40, -50),
    P("Electronic",          8,   30,  20, -20,  20,  10,  20,  30,  30),
    P("Flat",                9,  -20, -20, -10,   0,   0,   0, -20, -20),
    P("Hip-Hop",            10,   20,  30, -10, -10,  20, -10,  20,  30),
    P("Jazz",               11,   20,  20, -20, -20,   0,  20,  30,  40),
    P("Latin",              12,    0,   0, -20, -20, -20,   0,  30,  50),
    P("Lounge",             13,  -10,  20,  40,  30,   0, -20,  20,  10),
    P("Piano",              14,    0,  30,  30,  20,  40,  50,  30,  40),
    P("Pop",                15,  -10,  10,  30,  30,  10, -10, -20, -30),
    P("R&B",                16,   60,  20, -20, -20,  20,  30,  30,  40),
    P("Rock",               17,   30,  20, -10, -10,  10,  30,  40,  50),
    P("Small Speakers",     18,   40,  30,  10,   0, -20, -30, -40, -40),
    P("Spoken Word",        19,  -30, -20,  10,  20,  20,  10,   0, -30),
    P("Treble Booster",     20,  -20, -20, -20, -10,  10,  20,  20,  40),
    P("Treble Reducer",     21,    0,   0,   0, -20, -30, -40, -40, -60),
};
#undef P

const scq_eq_preset_t *scq_eq_preset_by_id(uint16_t id)
{
    for (unsigned i = 0; i < SCQ_EQ_PRESET_COUNT; i++)
        if (scq_eq_presets[i].id == id) return &scq_eq_presets[i];
    return 0;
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

void scq_eq_apply_drc(const int16_t in[SCQ_EQ_BANDS], int16_t out[SCQ_EQ_BANDS])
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
        if (v < SCQ_EQ_MIN) v = SCQ_EQ_MIN;
        if (v > SCQ_EQ_MAX) v = SCQ_EQ_MAX;
        out[i] = (int16_t)v;
    }
    out[8] = 0;       /* BAND_DEFAULTS */
    out[9] = -120;
}

/* ---- builders ----------------------------------------------------------------------------- */
unsigned scq_build_request_state(uint8_t *out, unsigned cap)
{
    return scq_encode(out, cap, SCQ_CMD_STATE, 0, 0);
}

unsigned scq_build_set_sound_modes(uint8_t *out, unsigned cap, const scq_sound_modes_t *sm)
{
    uint8_t b[7];
    scq_sound_modes_bytes(sm, b);
    return scq_encode(out, cap, SCQ_CMD_SET_SOUND_MODES, b, sizeof b);
}

/* A HearID volume block (10 bytes) as the set packet sends it back: an absent channel (first byte
 * 0xff) goes out as ff x9 then 00; a present one is re-encoded (values clamp at 134 -> 0xfe). */
static unsigned put_hear_vol(uint8_t *o, const uint8_t *raw)
{
    if (raw[0] == 0xff) {
        for (unsigned i = 0; i < 9; i++) o[i] = 0xff;
        o[9] = 0;
    } else {
        for (unsigned i = 0; i < 10; i++) o[i] = raw[i] > 0xfe ? 0xfe : raw[i];
    }
    return 10;
}

unsigned scq_build_set_equalizer(uint8_t *out, unsigned cap, const scq_state_t *st,
                                 uint16_t preset_id, const int16_t bands[SCQ_EQ_BANDS])
{
    uint8_t b[2 + 2 + 20 + 2 + 1 + 20 + 4 + 1 + 20 + 20 + 1];
    const uint8_t *h = st->hear_id_raw;
    unsigned n = 0;
    int16_t drc[SCQ_EQ_BANDS];

    b[n++] = (uint8_t)(preset_id & 0xff);
    b[n++] = (uint8_t)(preset_id >> 8);
    b[n++] = h[46];                                  /* favorite music genre (le u16) */
    b[n++] = h[47];
    for (unsigned c = 0; c < SCQ_EQ_CHANNELS; c++)
        for (unsigned i = 0; i < SCQ_EQ_BANDS; i++) b[n++] = vol_to_byte(bands[i]);
    b[n++] = st->hear_id_initialized ? 0x00 : 0xff;
    b[n++] = st->hear_id_initialized ? 0x00 : 0xff;
    b[n++] = 0;                                      /* HearID is switched off when an EQ is chosen */
    n += put_hear_vol(b + n, h + 1);
    n += put_hear_vol(b + n, h + 11);
    for (unsigned i = 0; i < 4; i++) b[n++] = h[21 + i];   /* time, big-endian, as received */
    b[n++] = h[25];                                  /* HearID type */
    n += put_hear_vol(b + n, h + 26);
    n += put_hear_vol(b + n, h + 36);
    scq_eq_apply_drc(bands, drc);
    for (unsigned c = 0; c < SCQ_EQ_CHANNELS; c++)
        for (unsigned i = 0; i < SCQ_EQ_BANDS; i++) b[n++] = vol_to_byte(drc[i]);
    b[n++] = 0;
    return scq_encode(out, cap, SCQ_CMD_SET_EQUALIZER, b, n);
}

unsigned scq_build_set_preset(uint8_t *out, unsigned cap, const scq_state_t *st, uint16_t preset_id)
{
    const scq_eq_preset_t *p = scq_eq_preset_by_id(preset_id);
    int16_t bands[SCQ_EQ_BANDS];
    if (!p) return 0;
    for (unsigned i = 0; i < SCQ_EQ_BANDS; i++) bands[i] = p->bands[i];
    return scq_build_set_equalizer(out, cap, st, preset_id, bands);
}

unsigned scq_build_set_custom_eq(uint8_t *out, unsigned cap, const scq_state_t *st, const int16_t visible[8])
{
    int16_t bands[SCQ_EQ_BANDS];
    for (unsigned i = 0; i < 8; i++) {
        int v = visible[i];
        if (v < -60) v = -60;
        if (v > 60) v = 60;
        bands[i] = (int16_t)v;
    }
    bands[8] = 0;      /* InvisibleBandsMode::Fixed([0, 0]) */
    bands[9] = 0;
    return scq_build_set_equalizer(out, cap, st, SCQ_EQ_CUSTOM_ID, bands);
}

unsigned scq_build_set_flag(uint8_t *out, unsigned cap, uint8_t c0, uint8_t c1, int on)
{
    uint8_t b = on ? 1 : 0;
    return scq_encode(out, cap, c0, c1, &b, 1);
}

unsigned scq_build_set_auto_power_off(uint8_t *out, unsigned cap, int enabled, unsigned index)
{
    uint8_t b[2] = { (uint8_t)(enabled ? 1 : 0), (uint8_t)(index > 3 ? 3 : index) };
    return scq_encode(out, cap, SCQ_CMD_SET_AUTO_POWER_OFF, b, 2);
}

unsigned scq_build_set_limit_volume(uint8_t *out, unsigned cap, int enabled, unsigned db)
{
    uint8_t b[2] = { (uint8_t)(enabled ? 1 : 0), (uint8_t)(db > 255 ? 255 : db) };
    return scq_encode(out, cap, SCQ_CMD_SET_LIMIT_VOLUME, b, 2);
}

unsigned scq_build_set_immersive(uint8_t *out, unsigned cap, unsigned mode)
{
    uint8_t b = (uint8_t)(mode > 2 ? 0 : mode);
    return scq_encode(out, cap, SCQ_CMD_SET_IMMERSIVE, &b, 1);
}

void scq_apply_sent(scq_state_t *st, const uint8_t *p, unsigned len)
{
    if (!st->valid || len < SCQ_HDR_LEN + 1u) return;
    const uint8_t *b = p + SCQ_HDR_LEN;
    unsigned n = len - SCQ_HDR_LEN - 1u;
    unsigned cmd = ((unsigned)p[5] << 8) | p[6];
    switch (cmd) {
    case 0x0681: if (n >= 7) scq_sound_modes_parse(&st->sm, b); break;
    case 0x0390: if (n >= 1) st->anc_personal = b[0] ? 1 : 0; break;
    case 0x0183: if (n >= 1) st->touch_tone = b[0] ? 1 : 0; break;
    case 0x1082: if (n >= 1) st->low_battery_prompt = b[0] ? 1 : 0; break;
    case 0x0186: if (n >= 2) { st->apo_enabled = b[0] ? 1 : 0; st->apo_index = b[1]; } break;
    case 0x2082: if (n >= 2) { st->limit_enabled = b[0] ? 1 : 0; st->limit_db = b[1]; } break;
    case 0x1281: if (n >= 1) st->immersive = b[0]; break;
    case 0x0b84: if (n >= 1) st->dual_connections = b[0] ? 1 : 0; break;
    case 0x0387:
        if (n >= 24) {
            st->eq_preset = (uint16_t)(b[0] | (b[1] << 8));
            for (unsigned c = 0; c < SCQ_EQ_CHANNELS; c++) {
                st->eq_present[c] = 1;
                for (unsigned i = 0; i < SCQ_EQ_BANDS; i++)
                    st->eq[c][i] = vol_from_byte(b[4 + c * SCQ_EQ_BANDS + i]);
            }
        }
        break;
    default: break;
    }
}
