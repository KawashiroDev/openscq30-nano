/*
 * OpenSCQ30 for iPod nano 7G — the settings page (LVGL surface app).
 *
 * NanoApps' resident owns Bluetooth and offers a serial (RFCOMM) link to the connected headphones
 * (sdk/hb_bt.h). This app:
 *   - asks for the Soundcore service (or the serial port) and drives the link from its frame callback,
 *   - runs the Soundcore conversation on it (proto/scq_link.c: state request, ack/retry),
 *   - turns taps into Soundcore packets (proto/scq_proto.c) that only get queued.
 * A tap is never Bluetooth work, and the page shows what the headset reports back.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "hb_sdk.h"
#include "hb_shared.h"
#include "hb_bt.h"
#include "scq_proto.h"
#include "scq_link.h"
#include "lvgl/lvgl.h"

#define W 240
#define C_BG     0x000000
#define C_CARD   0x1c1c1e
#define C_TEXT   0xffffff
#define C_DIM    0x8e8e93
#define C_ACCENT 0x0a84ff
#define C_GOOD   0x30d158
#define C_WARN   0xff9f0a

/* ---- the link ---------------------------------------------------------------------------- */
#define MAX_ATTEMPTS      3
#define RETRY_SPACING_MS  5000u

static hb_bt_service_t s_svc[2];      /* Soundcore's vendor service, else the serial port */
static hb_bt_status_t s_st;
static scq_link_t s_link;
static int s_attempts, s_gave_up, s_no_response;
static int s_silent;                  /* sessions in a row on which the state request went unanswered */
static uint32_t s_next_try;
#define S (s_link.state)              /* the headset state, as last reported */
static int16_t s_custom[8];           /* the custom EQ being edited */

static void services_init(void)
{
    /* OpenSCQ30 (device.rs): class UUID 0cf12d31-fac3-4553-bd80-d6832e7xxxxx, the last 20 bits vary */
    static const uint8_t vendor[16] = {
        0x0c, 0xf1, 0x2d, 0x31, 0xfa, 0xc3, 0x45, 0x53, 0xbd, 0x80, 0xd6, 0x83, 0x2e, 0x70, 0x00, 0x00
    };
    for (int i = 0; i < 16; i++) {
        s_svc[0].uuid[i] = vendor[i];
        s_svc[0].mask[i] = i < 13 ? 0xff : i == 13 ? 0xf0 : 0x00;
    }
    hb_bt_uuid16(&s_svc[1], 0x1101);
}

static int pipe_write(void *ctx, const uint8_t *p, unsigned n)
{
    const hb_bt_api_t *bt = (const hb_bt_api_t *)ctx;
    return bt->write(p, n);
}

static int pipe_read(void *ctx, uint8_t *p, unsigned cap)
{
    const hb_bt_api_t *bt = (const hb_bt_api_t *)ctx;
    return bt->read(p, cap);
}

/* Each frame: keep the link going, connect a bounded number of times per headset. */
static void link_tick(const hb_bt_api_t *bt, uint32_t now)
{
    bt->poll();
    s_st.size = sizeof s_st;
    bt->status(&s_st);
    if (!s_st.device) { s_attempts = 0; s_gave_up = 0; s_no_response = 0; s_silent = 0; }

    if (s_st.phase == HB_BT_OPEN) {
        if (!s_link.active) scq_link_start(&s_link, now);
        scq_link_poll(&s_link, now);
        if (S.valid) { s_attempts = 0; s_silent = 0; }
        if (s_link.stalled || s_link.no_response) {
            /* A stuck or silent session: start a new one (counts as an attempt). Silent twice in a
             * row: the channel works, but nothing speaks Soundcore on it. */
            hb_trace_log("SCQDROP ", s_link.stalled, s_link.no_response);
            if (s_link.no_response && ++s_silent >= 2) { s_no_response = 1; s_gave_up = 1; }
            scq_link_stop(&s_link);
            bt->close();
        }
        return;
    }
    if (s_link.active) scq_link_stop(&s_link);
    if ((s_st.phase != HB_BT_IDLE && s_st.phase != HB_BT_FAILED) || !s_st.device || s_gave_up) return;
    if ((int32_t)(now - s_next_try) < 0) return;
    if (s_st.phase == HB_BT_FAILED && s_st.err == HB_BT_ERR_NO_SERVICE) { s_gave_up = 1; return; }
    if (s_attempts >= MAX_ATTEMPTS) { s_gave_up = 1; return; }
    s_attempts++;
    s_next_try = now + RETRY_SPACING_MS;
    hb_trace_log("SCQOPEN ", (uint32_t)s_attempts, 0);
    bt->open(s_svc, 2);
}

static void send_pkt(const uint8_t *p, unsigned n)
{
    if (!n) return;
    if (scq_link_submit(&s_link, p, n) == 0) scq_apply_sent(&S, p, n);   /* show it now; the headset has the last word */
}

/* ---- widgets -------------------------------------------------------------------------------- */
static lv_obj_t *s_status, *s_sub, *s_retry, *s_body;
static lv_obj_t *s_batt[3];
static lv_obj_t *s_amb, *s_nc_box, *s_ncmode, *s_adapt, *s_scene, *s_manual_row, *s_manual, *s_manual_lbl;
static lv_obj_t *s_tr_box, *s_trans, *s_wind_row, *s_wind;
static lv_obj_t *s_eq, *s_custom_box, *s_eq_sl[8];
static lv_obj_t *s_imm;
static lv_obj_t *s_touch, *s_lowbat, *s_dual, *s_apo, *s_apo_sel, *s_limit, *s_limit_lbl;
static lv_obj_t *s_about;

static const char *const k_amb_map[]    = { "ANC", "Normal", "Transp.", "" };
static const char *const k_ncmode_map[] = { "Adaptive", "Scene", "Manual", "" };
static const char *const k_adapt_map[]  = { "Weak", "Medium", "Strong", "" };
static const char *const k_scene_map[]  = { "Transport", "Outdoor", "Indoor", "" };
static const char *const k_trans_map[]  = { "Full", "Vocal", "" };
static const char *const k_imm_map[]    = { "Off", "Gaming", "Movie", "" };
static const char *const k_apo_map[]    = { "10m", "20m", "30m", "60m", "" };
static const char *const k_band_lbl[8]  = { "100", "200", "400", "800", "1k6", "3k2", "6k4", "12k" };

static lv_obj_t *card(lv_obj_t *parent, const char *title)
{
    if (title) {
        lv_obj_t *h = lv_label_create(parent);
        lv_label_set_text(h, title);
        lv_obj_set_style_text_color(h, lv_color_hex(C_DIM), 0);
        lv_obj_set_style_text_font(h, &lv_font_montserrat_14, 0);
        lv_obj_set_style_pad_left(h, 10, 0);
        lv_obj_set_style_pad_top(h, 6, 0);
    }
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_set_width(c, W - 16);
    lv_obj_set_height(c, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(c, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(c, 0, 0);
    lv_obj_set_style_radius(c, 12, 0);
    lv_obj_set_style_pad_all(c, 8, 0);
    lv_obj_set_style_pad_row(c, 8, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    return c;
}

static lv_obj_t *box(lv_obj_t *parent)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_set_width(b, lv_pct(100));
    lv_obj_set_height(b, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_set_style_pad_row(b, 8, 0);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    return b;
}

static lv_obj_t *text(lv_obj_t *parent, const char *s, const lv_font_t *f, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, s);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    return l;
}

static lv_obj_t *segmented(lv_obj_t *parent, const char *const *map, lv_event_cb_t cb)
{
    lv_obj_t *m = lv_buttonmatrix_create(parent);
    lv_buttonmatrix_set_map(m, map);
    lv_buttonmatrix_set_button_ctrl_all(m, LV_BUTTONMATRIX_CTRL_CHECKABLE);
    lv_buttonmatrix_set_one_checked(m, true);
    lv_obj_set_width(m, lv_pct(100));
    lv_obj_set_height(m, 38);
    lv_obj_set_style_bg_color(m, lv_color_hex(0x2c2c2e), 0);
    lv_obj_set_style_border_width(m, 0, 0);
    lv_obj_set_style_pad_all(m, 2, 0);
    lv_obj_set_style_pad_gap(m, 2, 0);
    lv_obj_set_style_radius(m, 9, 0);
    lv_obj_set_style_bg_color(m, lv_color_hex(0x2c2c2e), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(m, lv_color_hex(0x636366), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(m, lv_color_hex(C_TEXT), LV_PART_ITEMS);
    lv_obj_set_style_text_font(m, &lv_font_montserrat_14, LV_PART_ITEMS);
    lv_obj_set_style_radius(m, 7, LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(m, 0, LV_PART_ITEMS);
    lv_obj_set_style_border_width(m, 0, LV_PART_ITEMS);
    lv_obj_add_event_cb(m, cb, LV_EVENT_VALUE_CHANGED, NULL);
    return m;
}

static void seg_set(lv_obj_t *m, unsigned idx)
{
    if (lv_buttonmatrix_has_button_ctrl(m, idx, LV_BUTTONMATRIX_CTRL_CHECKED)) return;
    lv_buttonmatrix_set_button_ctrl(m, idx, LV_BUTTONMATRIX_CTRL_CHECKED);
}

static unsigned seg_get(lv_event_t *e)
{
    return lv_buttonmatrix_get_selected_button((lv_obj_t *)lv_event_get_target(e));
}

static lv_obj_t *switch_row(lv_obj_t *parent, const char *label, lv_event_cb_t cb, lv_obj_t **row_out)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(r, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(r, 0, 0);
    lv_obj_set_style_pad_all(r, 0, 0);
    lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *l = text(r, label, &lv_font_montserrat_16, C_TEXT);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *sw = lv_switch_create(r);
    lv_obj_set_size(sw, 50, 28);
    lv_obj_align(sw, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_bg_color(sw, lv_color_hex(C_GOOD), LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_add_event_cb(sw, cb, LV_EVENT_VALUE_CHANGED, NULL);
    if (row_out) *row_out = r;
    return sw;
}

static int sw_on(lv_event_t *e) { return lv_obj_has_state((lv_obj_t *)lv_event_get_target(e), LV_STATE_CHECKED); }

static void sw_set(lv_obj_t *sw, int on)
{
    if (lv_obj_has_state(sw, LV_STATE_PRESSED)) return;
    if (on) lv_obj_add_state(sw, LV_STATE_CHECKED);
    else lv_obj_remove_state(sw, LV_STATE_CHECKED);
}

static void show(lv_obj_t *o, int on)
{
    if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

/* ---- actions -------------------------------------------------------------------------------- */
static void send_modes(const scq_sound_modes_t *sm)
{
    uint8_t p[32];
    send_pkt(p, scq_build_set_sound_modes(p, sizeof p, sm));
}

static void refresh(void);

static void on_amb(lv_event_t *e)
{
    static const uint8_t v[3] = { SCQ_AMBIENT_NC, SCQ_AMBIENT_NORMAL, SCQ_AMBIENT_TRANSPARENCY };
    unsigned i = seg_get(e);
    if (i > 2) return;
    scq_sound_modes_t sm = S.sm;
    sm.ambient = v[i];
    send_modes(&sm);
    refresh();
}

static void on_ncmode(lv_event_t *e)
{
    static const uint8_t v[3] = { SCQ_NCMODE_ADAPTIVE, SCQ_NCMODE_MULTISCENE, SCQ_NCMODE_MANUAL };
    unsigned i = seg_get(e);
    if (i > 2) return;
    scq_sound_modes_t sm = S.sm;
    sm.nc_mode = v[i];
    send_modes(&sm);
    refresh();
}

static void on_adapt(lv_event_t *e)
{
    unsigned i = seg_get(e);
    if (i > 2) return;
    scq_sound_modes_t sm = S.sm;
    sm.adaptive = (uint8_t)(SCQ_ADAPTIVE_WEAK + i);
    send_modes(&sm);
}

static void on_scene(lv_event_t *e)
{
    unsigned i = seg_get(e);
    if (i > 2) return;
    scq_sound_modes_t sm = S.sm;
    sm.scene = (uint8_t)i;
    send_modes(&sm);
}

static void on_trans(lv_event_t *e)
{
    unsigned i = seg_get(e);
    if (i > 1) return;
    scq_sound_modes_t sm = S.sm;
    sm.transparency = (uint8_t)i;
    send_modes(&sm);
}

static void on_manual(lv_event_t *e)
{
    lv_obj_t *sl = (lv_obj_t *)lv_event_get_target(e);
    int v = lv_slider_get_value(sl);
    lv_label_set_text_fmt(s_manual_lbl, "Strength %d", v);
    if (lv_event_get_code(e) != LV_EVENT_RELEASED) return;
    scq_sound_modes_t sm = S.sm;
    sm.manual_level = (uint8_t)v;
    send_modes(&sm);
}

static void on_wind(lv_event_t *e)
{
    scq_sound_modes_t sm = S.sm;
    sm.wind = (uint8_t)((sm.wind & ~1u) | (sw_on(e) ? 1u : 0u));
    send_modes(&sm);
}

static void send_custom(void)
{
    uint8_t p[160];
    send_pkt(p, scq_build_set_custom_eq(p, sizeof p, &S, s_custom));
}

static void on_eq(lv_event_t *e)
{
    unsigned sel = lv_dropdown_get_selected((lv_obj_t *)lv_event_get_target(e));
    if (sel < SCQ_EQ_PRESET_COUNT) {
        uint8_t p[160];
        send_pkt(p, scq_build_set_preset(p, sizeof p, &S, scq_eq_presets[sel].id));
    } else {
        send_custom();
    }
    refresh();
}

static void on_band(lv_event_t *e)
{
    lv_obj_t *sl = (lv_obj_t *)lv_event_get_target(e);
    unsigned band = (unsigned)(uintptr_t)lv_event_get_user_data(e);
    if (band < 8) s_custom[band] = (int16_t)(lv_slider_get_value(sl) * 10);   /* slider: whole dB */
    if (lv_event_get_code(e) == LV_EVENT_RELEASED) send_custom();
}

static void on_imm(lv_event_t *e)
{
    unsigned i = seg_get(e);
    uint8_t p[16];
    if (i > 2) return;
    send_pkt(p, scq_build_set_immersive(p, sizeof p, i));
}

static void on_touch(lv_event_t *e)
{
    uint8_t p[16];
    send_pkt(p, scq_build_set_flag(p, sizeof p, SCQ_CMD_SET_TOUCH_TONE, sw_on(e)));
}

static void on_lowbat(lv_event_t *e)
{
    uint8_t p[16];
    send_pkt(p, scq_build_set_flag(p, sizeof p, SCQ_CMD_SET_LOW_BATTERY, sw_on(e)));
}

static void on_dual(lv_event_t *e)
{
    uint8_t p[16];
    send_pkt(p, scq_build_set_flag(p, sizeof p, SCQ_CMD_SET_DUAL_CONN, sw_on(e)));
}

static void on_apo(lv_event_t *e)
{
    uint8_t p[16];
    send_pkt(p, scq_build_set_auto_power_off(p, sizeof p, sw_on(e), S.apo_index));
    refresh();
}

static void on_apo_sel(lv_event_t *e)
{
    unsigned i = seg_get(e);
    uint8_t p[16];
    if (i > 3) return;
    send_pkt(p, scq_build_set_auto_power_off(p, sizeof p, 1, i));
    refresh();
}

static void on_limit(lv_event_t *e)
{
    uint8_t p[16];
    send_pkt(p, scq_build_set_limit_volume(p, sizeof p, sw_on(e), S.limit_db));
}

static void on_retry(lv_event_t *e)
{
    (void)e;
    s_attempts = 0;
    s_gave_up = 0;
    s_silent = 0;
    s_no_response = 0;
    s_next_try = 0;
}

/* ---- presentation --------------------------------------------------------------------------- */
static const char *err_text(void)
{
    if (s_no_response) return "No answer. Only the Soundcore P40i is supported.";
    switch (s_st.err) {
    case HB_BT_ERR_NO_DEVICE:     return "The headphones disconnected.";
    case HB_BT_ERR_L2CAP_OPEN:    return "The iPod could not open a channel to the headphones.";
    case HB_BT_ERR_L2CAP_TIMEOUT: return "The headphones did not accept the connection.";
    case HB_BT_ERR_SDP:
    case HB_BT_ERR_SDP_TIMEOUT:   return "Could not read the headphones' services.";
    case HB_BT_ERR_NO_SERVICE:    return "These headphones offer no Soundcore controls.";
    case HB_BT_ERR_RFCOMM:        return "The control channel could not be opened.";
    case HB_BT_ERR_RFCOMM_BUSY:   return "Another connection is using the control channel.";
    case HB_BT_ERR_CLOSED:        return "The connection closed.";
    default:                      return "Not connected.";
    }
}

static void battery_text(lv_obj_t *l, const char *name, unsigned lvl, int chg, int known)
{
    if (!known || lvl > 5) lv_label_set_text_fmt(l, "%s\n--", name);
    else lv_label_set_text_fmt(l, "%s\n%u%%%s", name, lvl * 20u, chg ? " " LV_SYMBOL_CHARGE : "");
}

static void refresh(void)
{
    const hb_bt_api_t *bt = hb_bt();
    int ready = bt && s_st.phase == HB_BT_OPEN && S.valid;

    if (!bt) {
        lv_label_set_text(s_status, "Resident needed");
        lv_label_set_text(s_sub, "This needs a NanoApps resident with Bluetooth serial support (hb_bt). Update NanoApps.");
        show(s_retry, 0);
    } else if (!s_st.device) {
        lv_label_set_text(s_status, "No headphones");
        lv_label_set_text(s_sub, "Connect your P40i in Settings > Bluetooth, then come back here.");
        show(s_retry, 0);
    } else if (ready) {
        int p40i = S.serial[0] == '3' && S.serial[1] == '9' && S.serial[2] == '5' && S.serial[3] == '5';
        lv_label_set_text(s_status, "Soundcore P40i");
        lv_label_set_text(s_sub, p40i ? "Connected" : "Connected - this may not be a P40i; some controls may not work.");
        show(s_retry, 0);
    } else if (s_gave_up || s_st.phase == HB_BT_FAILED || s_st.phase == HB_BT_IDLE) {
        int starting = s_st.phase == HB_BT_IDLE && !s_gave_up && !s_no_response;
        lv_label_set_text(s_status, "Not connected");
        lv_label_set_text(s_sub, starting ? "Starting..." : err_text());
        show(s_retry, !starting);
    } else {
        const char *step = s_st.phase <= HB_BT_SDP_QUERY ? "Finding the control service..." :
                           s_st.phase <= HB_BT_RFC_SETUP ? "Opening the control channel..." : "Reading settings...";
        lv_label_set_text(s_status, "Connecting");
        lv_label_set_text(s_sub, step);
        show(s_retry, 0);
    }
    show(s_body, ready);
    if (!ready) return;

    battery_text(s_batt[0], "Left", S.batt_l, S.chg_l, 1);
    battery_text(s_batt[1], "Right", S.batt_r, S.chg_r, S.tws_connected || S.batt_r);
    battery_text(s_batt[2], "Case", S.batt_case, 0, S.batt_case != 0xff);

    const scq_sound_modes_t *sm = &S.sm;
    seg_set(s_amb, sm->ambient == SCQ_AMBIENT_NC ? 0 : sm->ambient == SCQ_AMBIENT_NORMAL ? 1 : 2);
    show(s_nc_box, sm->ambient == SCQ_AMBIENT_NC);
    show(s_tr_box, sm->ambient == SCQ_AMBIENT_TRANSPARENCY);
    show(s_wind_row, sm->ambient != SCQ_AMBIENT_NORMAL);
    seg_set(s_ncmode, sm->nc_mode == SCQ_NCMODE_ADAPTIVE ? 0 : sm->nc_mode == SCQ_NCMODE_MULTISCENE ? 1 : 2);
    show(s_adapt, sm->nc_mode == SCQ_NCMODE_ADAPTIVE);
    show(s_scene, sm->nc_mode == SCQ_NCMODE_MULTISCENE);
    show(s_manual_row, sm->nc_mode == SCQ_NCMODE_MANUAL);
    if (sm->adaptive >= 1 && sm->adaptive <= 3) seg_set(s_adapt, sm->adaptive - 1u);
    if (sm->scene <= 2) seg_set(s_scene, sm->scene);
    if (!lv_obj_has_state(s_manual, LV_STATE_PRESSED)) {
        lv_slider_set_value(s_manual, sm->manual_level, LV_ANIM_OFF);
        lv_label_set_text_fmt(s_manual_lbl, "Strength %u", sm->manual_level);
    }
    if (sm->transparency <= 1) seg_set(s_trans, sm->transparency);
    sw_set(s_wind, sm->wind & 1u);

    int custom = S.eq_preset == SCQ_EQ_CUSTOM_ID || !scq_eq_preset_by_id(S.eq_preset);
    unsigned sel = SCQ_EQ_PRESET_COUNT;
    for (unsigned i = 0; i < SCQ_EQ_PRESET_COUNT; i++) if (scq_eq_presets[i].id == S.eq_preset) sel = i;
    if (!lv_dropdown_is_open(s_eq)) lv_dropdown_set_selected(s_eq, sel);
    show(s_custom_box, custom);
    if (custom) {
        for (unsigned b = 0; b < 8; b++) {
            if (lv_obj_has_state(s_eq_sl[b], LV_STATE_PRESSED)) continue;
            int v = S.eq_present[0] ? S.eq[0][b] : 0;
            if (v < -60) v = -60;
            if (v > 60) v = 60;
            s_custom[b] = (int16_t)v;
            lv_slider_set_value(s_eq_sl[b], v / 10, LV_ANIM_OFF);
        }
    }

    if (S.immersive <= 2) seg_set(s_imm, S.immersive);
    sw_set(s_touch, S.touch_tone);
    sw_set(s_lowbat, S.low_battery_prompt);
    sw_set(s_dual, S.dual_connections);
    sw_set(s_apo, S.apo_enabled);
    show(s_apo_sel, S.apo_enabled);
    if (S.apo_index <= 3) seg_set(s_apo_sel, S.apo_index);
    sw_set(s_limit, S.limit_enabled);
    lv_label_set_text_fmt(s_limit_lbl, "Limit to %u dB", S.limit_db);

    lv_label_set_text_fmt(s_about,
        "Firmware  L %s  R %s\nSerial  %s\nRFCOMM channel %d (%s)\nPackets %u  acks %u  failed %u",
        S.fw_l[0] ? S.fw_l : "-", S.fw_r[0] ? S.fw_r : "-", S.serial,
        (int)s_st.channel, s_st.match == 0 ? "Soundcore" : "serial port",
        s_link.rx_packets, s_link.acks, s_link.req_failures);
}

/* ---- build ------------------------------------------------------------------------------------ */
static void build(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(scr, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_top(scr, 10, 0);
    lv_obj_set_style_pad_bottom(scr, 24, 0);
    lv_obj_set_style_pad_row(scr, 6, 0);
    lv_obj_set_scroll_dir(scr, LV_DIR_VER);

    /* header */
    lv_obj_t *hdr = box(scr);
    lv_obj_set_width(hdr, W - 16);
    s_status = text(hdr, "Connecting", &lv_font_montserrat_24, C_TEXT);
    s_sub = text(hdr, "", &lv_font_montserrat_14, C_DIM);
    lv_label_set_long_mode(s_sub, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_sub, lv_pct(100));
    s_retry = lv_button_create(hdr);
    lv_obj_set_size(s_retry, lv_pct(100), 40);
    lv_obj_set_style_bg_color(s_retry, lv_color_hex(C_ACCENT), 0);
    lv_obj_set_style_radius(s_retry, 10, 0);
    lv_obj_add_event_cb(s_retry, on_retry, LV_EVENT_CLICKED, NULL);
    lv_obj_center(text(s_retry, "Try Again", &lv_font_montserrat_16, C_TEXT));
    show(s_retry, 0);

    s_body = box(scr);
    lv_obj_set_width(s_body, W);
    lv_obj_set_flex_align(s_body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(s_body, 6, 0);

    /* battery */
    lv_obj_t *bc = card(s_body, "BATTERY");
    lv_obj_set_flex_flow(bc, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bc, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    for (unsigned i = 0; i < 3; i++) {
        s_batt[i] = text(bc, "", &lv_font_montserrat_16, C_TEXT);
        lv_obj_set_style_text_align(s_batt[i], LV_TEXT_ALIGN_CENTER, 0);
    }

    /* noise control */
    lv_obj_t *nc = card(s_body, "NOISE CONTROL");
    s_amb = segmented(nc, k_amb_map, on_amb);
    s_nc_box = box(nc);
    s_ncmode = segmented(s_nc_box, k_ncmode_map, on_ncmode);
    s_adapt = segmented(s_nc_box, k_adapt_map, on_adapt);
    s_scene = segmented(s_nc_box, k_scene_map, on_scene);
    s_manual_row = box(s_nc_box);
    s_manual_lbl = text(s_manual_row, "Strength", &lv_font_montserrat_14, C_DIM);
    s_manual = lv_slider_create(s_manual_row);
    lv_slider_set_range(s_manual, 1, 5);
    lv_obj_set_width(s_manual, lv_pct(92));
    lv_obj_set_style_margin_left(s_manual, 8, 0);
    lv_obj_add_event_cb(s_manual, on_manual, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(s_manual, on_manual, LV_EVENT_RELEASED, NULL);
    s_tr_box = box(nc);
    s_trans = segmented(s_tr_box, k_trans_map, on_trans);
    s_wind = switch_row(nc, "Wind reduction", on_wind, &s_wind_row);

    /* equalizer */
    lv_obj_t *eq = card(s_body, "EQUALIZER");
    s_eq = lv_dropdown_create(eq);
    {
        static char opts[512];
        unsigned n = 0;
        for (unsigned i = 0; i < SCQ_EQ_PRESET_COUNT; i++) {
            for (const char *c = scq_eq_presets[i].name; *c && n < sizeof opts - 2; c++) opts[n++] = *c;
            opts[n++] = '\n';
        }
        const char *cu = "Custom";
        while (*cu) opts[n++] = *cu++;
        opts[n] = 0;
        lv_dropdown_set_options_static(s_eq, opts);
    }
    lv_obj_set_width(s_eq, lv_pct(100));
    lv_obj_set_style_bg_color(s_eq, lv_color_hex(0x2c2c2e), 0);
    lv_obj_set_style_text_color(s_eq, lv_color_hex(C_TEXT), 0);
    lv_obj_set_style_border_width(s_eq, 0, 0);
    lv_obj_add_event_cb(s_eq, on_eq, LV_EVENT_VALUE_CHANGED, NULL);
    s_custom_box = lv_obj_create(eq);
    lv_obj_set_size(s_custom_box, lv_pct(100), 150);
    lv_obj_set_style_bg_opa(s_custom_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_custom_box, 0, 0);
    lv_obj_set_style_pad_all(s_custom_box, 0, 0);
    lv_obj_remove_flag(s_custom_box, LV_OBJ_FLAG_SCROLLABLE);
    for (unsigned b = 0; b < 8; b++) {
        int x = 4 + (int)b * 26;
        lv_obj_t *sl = lv_slider_create(s_custom_box);
        lv_slider_set_range(sl, -6, 6);
        lv_obj_set_size(sl, 8, 110);
        lv_obj_set_pos(sl, x + 5, 6);
        lv_obj_add_event_cb(sl, on_band, LV_EVENT_VALUE_CHANGED, (void *)(uintptr_t)b);
        lv_obj_add_event_cb(sl, on_band, LV_EVENT_RELEASED, (void *)(uintptr_t)b);
        lv_obj_add_flag(sl, LV_OBJ_FLAG_ADV_HITTEST);
        lv_obj_set_ext_click_area(sl, 8);
        s_eq_sl[b] = sl;
        lv_obj_t *l = text(s_custom_box, k_band_lbl[b], &lv_font_montserrat_14, C_DIM);
        lv_obj_set_pos(l, x - 2, 126);
    }

    /* immersive experience */
    lv_obj_t *im = card(s_body, "IMMERSIVE EXPERIENCE");
    s_imm = segmented(im, k_imm_map, on_imm);

    /* settings */
    lv_obj_t *st = card(s_body, "SETTINGS");
    s_touch = switch_row(st, "Touch tone", on_touch, 0);
    s_lowbat = switch_row(st, "Low battery prompt", on_lowbat, 0);
    s_dual = switch_row(st, "Dual connections", on_dual, 0);
    s_apo = switch_row(st, "Auto power off", on_apo, 0);
    s_apo_sel = segmented(st, k_apo_map, on_apo_sel);
    lv_obj_t *lim_row;
    s_limit = switch_row(st, "Volume limit", on_limit, &lim_row);
    s_limit_lbl = text(st, "", &lv_font_montserrat_14, C_DIM);

    /* about */
    lv_obj_t *ab = card(s_body, "ABOUT");
    s_about = text(ab, "", &lv_font_montserrat_14, C_DIM);
    lv_label_set_long_mode(s_about, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_about, lv_pct(100));
    text(ab, "OpenSCQ30 port for iPod nano. GPL-3.0.", &lv_font_montserrat_14, C_DIM);

    show(s_body, 0);
}

/* ---- tick ---------------------------------------------------------------------------------- */
static uint32_t s_last_ui;
static uint32_t s_last_sig = 0xffffffffu, s_seq = 0xffffffffu;

static void tick(void)
{
    const hb_bt_api_t *bt = hb_bt();
    uint32_t now = hb_time_uptime_ms();
    if (bt) link_tick(bt, now);
    if ((int32_t)(now - s_last_ui) < 100) return;      /* the page needs 10 Hz, not the frame rate */
    s_last_ui = now;
    uint32_t sig = (uint32_t)s_st.phase | (uint32_t)s_st.err << 8 | (uint32_t)s_st.device << 16 |
                   (uint32_t)s_gave_up << 17 | (uint32_t)s_no_response << 18 | (uint32_t)(bt != 0) << 19;
    if (s_link.state_seq != s_seq || sig != s_last_sig) {
        s_seq = s_link.state_seq;
        s_last_sig = sig;
        refresh();
    }
}

HB_APP_ENTRY(payload_entry)
{
    hb_trace_init();
    hb_trace_log("SCQAPP  ", 1, 0);
    services_init();
    const hb_bt_api_t *bt = hb_bt();
    scq_pipe_t pipe = { pipe_write, pipe_read, (void *)bt };
    scq_link_init(&s_link, &pipe);
    /* Start from a new session: a link left from an earlier visit may have gone stale while the nano
     * slept (older residents keep it open after the app exits). The channel is remembered, so
     * reconnecting skips the service lookup. */
    if (bt) bt->close();
    build(lv_screen_active());
    refresh();
    hb_lv_set_frame_cb(tick);
}
