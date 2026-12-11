/*
 * OpenSCQ30 for iPod nano 7G — the settings page (LVGL surface app).
 *
 * NanoApps (1.1.5 and later) owns Bluetooth and offers a serial (RFCOMM) link to the connected
 * headphones (sdk/hb_bt.h). This app:
 *   - asks which Soundcore model the connected headphones are, once per headset, and remembers the
 *     answer (in /Data/OpenSCQ30/headsets.txt, by Bluetooth address), as OpenSCQ30 does,
 *   - asks for the Soundcore service (or the serial port) and drives the link from its frame callback,
 *   - runs the Soundcore conversation on it (proto/scq_link.c: state request, ack/retry),
 *   - builds the page from the model's settings (proto/scq_models.c) and turns taps into packets
 *     (proto/scq_device.c) that only get queued.
 * A tap is never Bluetooth work, and the page shows what the headset reports back.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "hb_sdk.h"
#include "hb_shared.h"
#include "hb_bt.h"
#include "scq_device.h"
#include "scq_link.h"
#include "lvgl/lvgl.h"

#define W 240
#define C_BG     0x000000
#define C_CARD   0x1c1c1e
#define C_CTRL   0x2c2c2e
#define C_SEL    0x636366
#define C_TEXT   0xffffff
#define C_DIM    0x8e8e93
#define C_ACCENT 0x0a84ff
#define C_GOOD   0x30d158
#define C_WARN   0xff9f0a

/* ---- remembered headsets ------------------------------------------------------------------------ */
/* One line per headset: its Bluetooth address (the bytes of hb_bt_status_t.bd, in that order) and the
 * model code chosen for it: "a1:b2:c3:d4:e5:f6 A3955". Most recently chosen first. */
#define DATA_DIR      "/Data/OpenSCQ30"
#define HEADSETS_PATH "/Data/OpenSCQ30/headsets.txt"
#define MAX_SAVED     16

typedef struct { uint8_t bd[6]; const scq_model_t *model; } saved_t;
static saved_t s_saved[MAX_SAVED];
static unsigned s_n_saved;
static int s_save_failed;

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int bd_eq(const uint8_t *a, const uint8_t *b)
{
    for (int i = 0; i < 6; i++) if (a[i] != b[i]) return 0;
    return 1;
}

static void saved_load(void)
{
    static char buf[MAX_SAVED * 32 + 1];
    uint32_t n = hb_fs_read(HEADSETS_PATH, buf, sizeof buf - 1);
    buf[n] = 0;
    s_n_saved = 0;
    for (char *p = buf; *p && s_n_saved < MAX_SAVED;) {
        char *line = p;
        while (*p && *p != '\n') p++;
        if (*p) *p++ = 0;
        saved_t e;
        int ok = 1;
        char *q = line;
        for (int i = 0; i < 6 && ok; i++) {
            int hi = hexval(q[0]), lo = hi >= 0 ? hexval(q[1]) : -1;
            if (hi < 0 || lo < 0) { ok = 0; break; }
            e.bd[i] = (uint8_t)(hi << 4 | lo);
            q += 2;
            if (i < 5) { if (*q != ':') ok = 0; else q++; }
        }
        if (!ok || *q != ' ') continue;
        q++;
        for (char *t = q; *t; t++) if (*t == '\r' || *t == ' ') { *t = 0; break; }
        e.model = scq_model_by_code(q);
        if (e.model) s_saved[s_n_saved++] = e;
    }
}

static void saved_write(void)
{
    static char buf[MAX_SAVED * 32];
    static const char hex[] = "0123456789abcdef";
    unsigned n = 0;
    for (unsigned i = 0; i < s_n_saved; i++) {
        for (int k = 0; k < 6; k++) {
            buf[n++] = hex[s_saved[i].bd[k] >> 4];
            buf[n++] = hex[s_saved[i].bd[k] & 15];
            buf[n++] = k < 5 ? ':' : ' ';
        }
        for (const char *c = s_saved[i].model->code; *c && n < sizeof buf - 2; c++) buf[n++] = *c;
        buf[n++] = '\n';
    }
    hb_fs_mkdir(DATA_DIR);
    s_save_failed = !hb_fs_write(HEADSETS_PATH, buf, n);
}

static const scq_model_t *saved_find(const uint8_t *bd)
{
    for (unsigned i = 0; i < s_n_saved; i++) if (bd_eq(s_saved[i].bd, bd)) return s_saved[i].model;
    return 0;
}

static void saved_put(const uint8_t *bd, const scq_model_t *m)
{
    unsigned i = 0;
    while (i < s_n_saved && !bd_eq(s_saved[i].bd, bd)) i++;
    if (i == s_n_saved) i = s_n_saved < MAX_SAVED ? s_n_saved++ : MAX_SAVED - 1;   /* full: drop the oldest */
    for (; i > 0; i--) s_saved[i] = s_saved[i - 1];
    for (int k = 0; k < 6; k++) s_saved[0].bd[k] = bd[k];
    s_saved[0].model = m;
    saved_write();
}

/* ---- the link ------------------------------------------------------------------------------------ */
#define MAX_ATTEMPTS      3
#define RETRY_SPACING_MS  5000u

static hb_bt_service_t s_svc[2];      /* Soundcore's vendor service, else the serial port */
static hb_bt_status_t s_st;
static scq_link_t s_link;
static int s_attempts, s_gave_up, s_no_response, s_mismatch;
static int s_silent;                  /* sessions in a row on which the state request went unanswered */
static uint32_t s_next_try;
static uint8_t s_bd[6];               /* the headset s_model is for */
static int s_have_dev;                /* s_bd is connected now */
static int s_bd_known;                /* s_bd is the headset last connected (or last saved) */
static const scq_model_t *s_pending;  /* chosen before any headset was known: for the next new one */
static const scq_model_t *s_model;    /* chosen for the connected headset; 0: not chosen yet */
static int s_picking;                 /* the headset picker is up */
#define D (s_link.dev)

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

static void reset_attempts(void)
{
    s_attempts = 0;
    s_gave_up = 0;
    s_silent = 0;
    s_no_response = 0;
    s_mismatch = 0;
    s_next_try = 0;
}

static void picker_show(int on);

/* Talk to the headset as model m from the next session on. */
static void use_model(const hb_bt_api_t *bt, const scq_model_t *m)
{
    if (s_link.active) {
        scq_link_stop(&s_link);
        if (bt) bt->close();
    }
    s_model = m;
    if (m) scq_link_set_model(&s_link, m);
    reset_attempts();
}

/* Each frame: notice which headset is connected, keep the link going, connect a bounded number of
 * times per headset. */
static void link_tick(const hb_bt_api_t *bt, uint32_t now)
{
    bt->poll();
    s_st.size = sizeof s_st;
    bt->status(&s_st);
    if (!s_st.device) {
        s_have_dev = 0;
        reset_attempts();
    } else if (!s_have_dev || !bd_eq(s_bd, s_st.bd)) {
        s_have_dev = 1;
        for (int i = 0; i < 6; i++) s_bd[i] = s_st.bd[i];
        s_bd_known = 1;
        const scq_model_t *m = saved_find(s_bd);
        if (!m && s_pending) { m = s_pending; saved_put(s_bd, m); }
        s_pending = 0;
        if (m != s_model || !m) use_model(bt, m);
        else reset_attempts();
        if (!m) picker_show(1);
        else if (s_picking) picker_show(0);
    }

    if (s_st.phase == HB_BT_OPEN) {
        if (!s_model || s_picking) {              /* nothing to say until the model is chosen */
            if (s_link.active) { scq_link_stop(&s_link); bt->close(); }
            return;
        }
        if (!s_link.active) scq_link_start(&s_link, now);
        scq_link_poll(&s_link, now);
        if (D.valid) { s_attempts = 0; s_silent = 0; }
        if (s_link.mismatch) {
            /* The headset answers, but not with what this model sends: the wrong model was chosen. */
            hb_trace_log("SCQMISM ", 0, 0);
            s_mismatch = 1;
            s_gave_up = 1;
            scq_link_stop(&s_link);
            bt->close();
        } else if (s_link.stalled || s_link.no_response) {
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
    if (!s_model || s_picking) return;
    if ((s_st.phase != HB_BT_IDLE && s_st.phase != HB_BT_FAILED) || !s_st.device || s_gave_up) return;
    if ((int32_t)(now - s_next_try) < 0) return;
    if (s_st.phase == HB_BT_FAILED && s_st.err == HB_BT_ERR_NO_SERVICE) { s_gave_up = 1; return; }
    if (s_attempts >= MAX_ATTEMPTS) { s_gave_up = 1; return; }
    s_attempts++;
    s_next_try = now + RETRY_SPACING_MS;
    hb_trace_log("SCQOPEN ", (uint32_t)s_attempts, 0);
    bt->open(s_svc, 2);
}

/* Change settings: queue the packets, then show the change (the headset has the last word). If the
 * queue is full nothing is sent, and the next refresh puts the control back. */
static void change(const scq_change_t *ch, unsigned n)
{
    static uint8_t out[SCQ_OUT_SLOTS * 128];
    unsigned len = scq_dev_set(&D, ch, n, out, sizeof out);
    if (len && scq_link_submit(&s_link, out, len) == 0) scq_dev_commit(&D, ch, n);
    s_link.state_seq++;
}

static void change1(const scq_setting_t *s, int value, const int16_t *bands)
{
    scq_change_t ch = { s, value, bands };
    change(&ch, 1);
}

/* ---- widgets ------------------------------------------------------------------------------------- */
static lv_obj_t *s_scr, *s_hdr, *s_status, *s_sub, *s_retry, *s_change_btn, *s_body, *s_picker;
static lv_obj_t *s_picker_sub, *s_picker_cancel;

static lv_obj_t *text(lv_obj_t *parent, const char *s, const lv_font_t *f, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, s);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    return l;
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

/* A titled card: returns its content box; *outer gets title + card (to hide both). */
static lv_obj_t *card(lv_obj_t *parent, const char *title, lv_obj_t **outer)
{
    lv_obj_t *o = box(parent);
    lv_obj_set_width(o, W - 16);
    lv_obj_set_style_pad_row(o, 4, 0);
    if (title) {
        lv_obj_t *h = text(o, title, &lv_font_montserrat_14, C_DIM);
        lv_obj_set_style_pad_left(h, 10, 0);
        lv_obj_set_style_pad_top(h, 6, 0);
    }
    lv_obj_t *c = lv_obj_create(o);
    lv_obj_set_width(c, lv_pct(100));
    lv_obj_set_height(c, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(c, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(c, 0, 0);
    lv_obj_set_style_radius(c, 12, 0);
    lv_obj_set_style_pad_all(c, 8, 0);
    lv_obj_set_style_pad_row(c, 8, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    if (outer) *outer = o;
    return c;
}

static lv_obj_t *button(lv_obj_t *parent, const char *label, uint32_t color, lv_event_cb_t cb, void *ud)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, lv_pct(100), 40);
    lv_obj_set_style_bg_color(b, lv_color_hex(color), 0);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    lv_obj_center(text(b, label, &lv_font_montserrat_16, C_TEXT));
    return b;
}

/* A row: label on the left, something on the right. */
static lv_obj_t *row(lv_obj_t *parent, const char *label, lv_obj_t **label_out)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(r, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(r, 0, 0);
    lv_obj_set_style_pad_all(r, 0, 0);
    lv_obj_set_style_min_height(r, 28, 0);
    lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *l = text(r, label, &lv_font_montserrat_16, C_TEXT);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
    if (label_out) *label_out = l;
    return r;
}

static void show(lv_obj_t *o, int on)
{
    if (!o) return;
    if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static int pressed(lv_obj_t *o) { return lv_obj_has_state(o, LV_STATE_PRESSED); }

/* ---- the settings page, built from the model ------------------------------------------------------ */
#define MAX_SETTINGS 48
#define MAX_OPTS     12

typedef struct {
    lv_obj_t *row;          /* hidden when the setting is not shown */
    lv_obj_t *ctl;          /* segmented, dropdown, switch, slider or value label */
    lv_obj_t *aux;          /* range: the "label value" text */
    uint8_t seg;            /* select shown as a segmented control */
    const char *map[MAX_OPTS + 1];
} widget_t;

enum { CARD_STATUS, CARD_SOUND, CARD_EQ, CARD_GENERAL, CARD_ABOUT, CARD_COUNT };

static widget_t s_w[MAX_SETTINGS];
static lv_obj_t *s_card[CARD_COUNT], *s_card_outer[CARD_COUNT];

/* Pages: the main page (battery, sound, about) and one each for the equalizer and the settings, so
 * the page being scrolled stays short (LVGL redraws all of what is on screen while scrolling). */
enum { PAGE_MAIN, PAGE_EQ, PAGE_SETTINGS, PAGE_COUNT };
static lv_obj_t *s_page[PAGE_COUNT], *s_nav_card, *s_nav[PAGE_COUNT], *s_nav_val[PAGE_COUNT];
static int s_page_cur;
static int s_page_req = -1;            /* a page to open on the next frame (not inside a tap's handler) */
static int s_built_page = -1;
static lv_obj_t *s_eq_box, *s_eq_sl[10], *s_eq_val, *s_eq_note, *s_about;
static int16_t s_custom[10];
static const scq_model_t *s_built;

static const scq_setting_t *setting_of(lv_event_t *e)
{
    unsigned i = (unsigned)(uintptr_t)lv_event_get_user_data(e);
    return s_built && i < s_built->n_settings ? &s_built->settings[i] : 0;
}

static void on_seg(lv_event_t *e)
{
    const scq_setting_t *s = setting_of(e);
    unsigned i = lv_buttonmatrix_get_selected_button((lv_obj_t *)lv_event_get_target(e));
    if (s && i < s->n_opts) change1(s, (int)i, 0);
}

static void on_dropdown(lv_event_t *e)
{
    const scq_setting_t *s = setting_of(e);
    int i = (int)lv_dropdown_get_selected((lv_obj_t *)lv_event_get_target(e));
    if (!s) return;
    if (s->kind == SK_EQ_PRESET && i >= (int)*D.model->eq->n_presets) i = -1;     /* custom */
    change1(s, i, 0);
}

static void on_switch(lv_event_t *e)
{
    const scq_setting_t *s = setting_of(e);
    if (s) change1(s, lv_obj_has_state((lv_obj_t *)lv_event_get_target(e), LV_STATE_CHECKED) ? 1 : 0, 0);
}

static int range_value(const scq_setting_t *s, lv_obj_t *sl)
{
    return s->min + lv_slider_get_value(sl) * (s->step ? s->step : 1);
}

static void on_range(lv_event_t *e)
{
    const scq_setting_t *s = setting_of(e);
    if (!s) return;
    unsigned i = (unsigned)(s - s_built->settings);
    int v = range_value(s, s_w[i].ctl);
    if (lv_event_get_code(e) == LV_EVENT_PRESS_LOST) {   /* became a scroll: put it back */
        s_link.state_seq++;
        return;
    }
    lv_label_set_text_fmt(s_w[i].aux, "%s  %d", s->label, v);
    if (lv_event_get_code(e) == LV_EVENT_RELEASED) change1(s, v, 0);
}

/* Equalizer bands: tenths of a dB for most models (slider in half dB), whole dB for the rest. */
static int band_scale(void) { return D.model->eq && D.model->eq->fraction ? 5 : 1; }

static void band_text(unsigned b, int v)
{
    const scq_eq_t *eq = D.model->eq;
    char hz[8];
    unsigned f = eq->band_hz ? eq->band_hz[b] : 0;
    if (f >= 1000) lv_snprintf(hz, sizeof hz, "%u.%uk", f / 1000, f % 1000 / 100);
    else lv_snprintf(hz, sizeof hz, "%u", f);
    if (eq->fraction) {
        int a = v < 0 ? -v : v;
        lv_label_set_text_fmt(s_eq_val, "%s Hz  %c%d.%d dB", hz, v < 0 ? '-' : '+', a / 10, a % 10);
    } else {
        lv_label_set_text_fmt(s_eq_val, "%s Hz  %c%d dB", hz, v < 0 ? '-' : '+', v < 0 ? -v : v);
    }
}

static void on_band(lv_event_t *e)
{
    unsigned b = (unsigned)(uintptr_t)lv_event_get_user_data(e);
    const scq_setting_t *s = scq_dev_setting(&D, "VolumeAdjustments");
    if (b >= 10 || !s) return;
    if (lv_event_get_code(e) == LV_EVENT_PRESS_LOST) { s_link.state_seq++; return; }
    s_custom[b] = (int16_t)(lv_slider_get_value(s_eq_sl[b]) * band_scale());
    band_text(b, s_custom[b]);
    if (lv_event_get_code(e) == LV_EVENT_RELEASED) change1(s, 0, s_custom);
}

static void style_dropdown(lv_obj_t *dd)
{
    lv_obj_set_style_bg_color(dd, lv_color_hex(C_CTRL), 0);
    lv_obj_set_style_text_color(dd, lv_color_hex(C_TEXT), 0);
    lv_obj_set_style_text_font(dd, &lv_font_montserrat_16, 0);
    lv_obj_set_style_border_width(dd, 0, 0);
    lv_obj_set_style_radius(dd, 9, 0);
}

static lv_obj_t *segmented(lv_obj_t *parent, const char **map, unsigned i)
{
    lv_obj_t *m = lv_buttonmatrix_create(parent);
    lv_buttonmatrix_set_map(m, map);
    lv_buttonmatrix_set_button_ctrl_all(m, LV_BUTTONMATRIX_CTRL_CHECKABLE);
    lv_buttonmatrix_set_one_checked(m, true);
    lv_obj_set_width(m, lv_pct(100));
    lv_obj_set_height(m, 38);
    lv_obj_set_style_bg_color(m, lv_color_hex(C_CTRL), 0);
    lv_obj_set_style_border_width(m, 0, 0);
    lv_obj_set_style_pad_all(m, 2, 0);
    lv_obj_set_style_pad_gap(m, 2, 0);
    lv_obj_set_style_radius(m, 9, 0);
    lv_obj_set_style_bg_color(m, lv_color_hex(C_CTRL), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(m, lv_color_hex(C_SEL), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(m, lv_color_hex(C_TEXT), LV_PART_ITEMS);
    lv_obj_set_style_text_font(m, &lv_font_montserrat_14, LV_PART_ITEMS);
    lv_obj_set_style_radius(m, 7, LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(m, 0, LV_PART_ITEMS);
    lv_obj_set_style_border_width(m, 0, LV_PART_ITEMS);
    lv_obj_add_event_cb(m, on_seg, LV_EVENT_VALUE_CHANGED, (void *)(uintptr_t)i);
    return m;
}

/* Short option lists fit a segmented control; longer ones get a dropdown. */
static int fits_segmented(const scq_setting_t *s)
{
    unsigned chars = 0;
    if (s->n_opts < 2 || s->n_opts > 3) return 0;
    for (unsigned o = 0; o < s->n_opts; o++) for (const char *c = s->opts[o].label; *c; c++) chars++;
    return chars <= 22;
}

static int str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int starts(const char *s, const char *prefix)
{
    while (*prefix) if (*s++ != *prefix++) return 0;
    return 1;
}

/* "IsChargingLeft" -> "BatteryLevelLeft": the battery row shows the charging state as an icon. */
static const scq_setting_t *battery_of(const scq_setting_t *charging)
{
    char id[40] = "BatteryLevel";
    unsigned n = 12;
    for (const char *c = charging->id + 10; *c && n < sizeof id - 1; c++) id[n++] = *c;
    id[n] = 0;
    return scq_dev_setting(&D, id);
}

static const scq_setting_t *charging_of(const scq_setting_t *battery)
{
    char id[40] = "IsCharging";
    unsigned n = 10;
    if (!starts(battery->id, "BatteryLevel")) return 0;
    for (const char *c = battery->id + 12; *c && n < sizeof id - 1; c++) id[n++] = *c;
    id[n] = 0;
    return scq_dev_setting(&D, id);
}

static int is_status(const scq_setting_t *s)
{
    const char *id = s->id;
    return id[0] == 'B' || (id[0] == 'I' && id[1] == 's') || (id[0] == 'C' && id[1] == 'a');  /* Battery*, IsCharging*, Case* */
}

static void build_eq(lv_obj_t *parent)
{
    const scq_eq_t *eq = D.model->eq;
    unsigned n = eq->visible > 10 ? 10 : eq->visible;
    int sc = band_scale();
    s_eq_box = box(parent);
    int editable = eq->custom_id != 0xffff;
    s_eq_val = text(s_eq_box, editable ? "Drag a slider to make a custom curve." : "This model has presets only.",
                    &lv_font_montserrat_14, C_DIM);
    lv_label_set_long_mode(s_eq_val, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_eq_val, lv_pct(100));
    lv_obj_t *area = lv_obj_create(s_eq_box);
    lv_obj_set_size(area, lv_pct(100), 158);
    lv_obj_set_style_bg_opa(area, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(area, 0, 0);
    lv_obj_set_style_pad_all(area, 0, 0);
    lv_obj_remove_flag(area, LV_OBJ_FLAG_SCROLLABLE);
    int pitch = (W - 32) / (int)n;
    for (unsigned b = 0; b < n; b++) {
        int x = (int)b * pitch + pitch / 2;
        lv_obj_t *sl = lv_slider_create(area);
        lv_slider_set_range(sl, eq->edit_min / sc, eq->edit_max / sc);
        lv_obj_set_size(sl, 8, 112);
        lv_obj_set_pos(sl, x - 4, 6);
        if (editable) {
            lv_obj_add_event_cb(sl, on_band, LV_EVENT_VALUE_CHANGED, (void *)(uintptr_t)b);
            lv_obj_add_event_cb(sl, on_band, LV_EVENT_RELEASED, (void *)(uintptr_t)b);
            lv_obj_add_event_cb(sl, on_band, LV_EVENT_PRESS_LOST, (void *)(uintptr_t)b);
            lv_obj_add_flag(sl, LV_OBJ_FLAG_ADV_HITTEST);
            lv_obj_set_ext_click_area(sl, pitch / 2 - 4 > 0 ? pitch / 2 - 4 : 0);
        } else {
            lv_obj_remove_flag(sl, LV_OBJ_FLAG_CLICKABLE);
        }
        s_eq_sl[b] = sl;
        if (eq->band_hz) {                           /* staggered: three digits do not fit side by side */
            unsigned f = eq->band_hz[b];
            lv_obj_t *l = text(area, "", &lv_font_montserrat_14, C_DIM);
            if (f >= 1000 && f % 1000 >= 100) lv_label_set_text_fmt(l, "%u.%uk", f / 1000, f % 1000 / 100);
            else if (f >= 1000) lv_label_set_text_fmt(l, "%uk", f / 1000);
            else lv_label_set_text_fmt(l, "%u", f);
            int lx = x - pitch, area_w = W - 32;
            lv_obj_set_width(l, pitch * 2);
            if (lx + pitch * 2 > area_w) {               /* the last one: keep it inside the card */
                lx = area_w - pitch * 2;
                lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_RIGHT, 0);
            } else {
                lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
            }
            lv_obj_set_pos(l, lx, b % 2 ? 140 : 122);
        }
    }
    for (unsigned b = n; b < 10; b++) s_eq_sl[b] = 0;
}

static int card_of(const scq_setting_t *s)
{
    switch (s->cat) {
    case CAT_INFO:  return is_status(s) ? CARD_STATUS : CARD_ABOUT;
    case CAT_SOUND: return CARD_SOUND;
    case CAT_EQ:    return CARD_EQ;
    default:        return CARD_GENERAL;
    }
}

/* Labels: only touch them when the text changes (a new text re-measures and re-lays out the page). */
static void label_set(lv_obj_t *l, const char *t)
{
    if (l && !str_eq(lv_label_get_text(l), t)) lv_label_set_text(l, t);
}

static void build_setting(unsigned i)
{
    const scq_setting_t *s = &s_built->settings[i];
    widget_t *w = &s_w[i];
    void *ud = (void *)(uintptr_t)i;
    lv_obj_t *parent = s_card[card_of(s)];

    switch (s->kind) {
    case SK_SELECT:
        if (fits_segmented(s)) {
            w->row = box(parent);
            lv_obj_set_style_pad_row(w->row, 4, 0);
            text(w->row, s->label, &lv_font_montserrat_14, C_DIM);
            for (unsigned o = 0; o < s->n_opts && o < MAX_OPTS; o++) w->map[o] = s->opts[o].label;
            w->map[s->n_opts < MAX_OPTS ? s->n_opts : MAX_OPTS] = "";
            w->ctl = segmented(w->row, w->map, i);
            w->seg = 1;
            break;
        }
        /* fall through: a dropdown */
    case SK_APO:
    case SK_EQ_PRESET: {
        static char opts[1024];
        unsigned n = 0;
        #define ADD(str) do { for (const char *c_ = (str); *c_ && n < sizeof opts - 2; c_++) opts[n++] = *c_; } while (0)
        if (s->kind == SK_EQ_PRESET) {
            const scq_eq_t *eq = s_built->eq;
            for (unsigned p = 0; p < *eq->n_presets; p++) { if (p) opts[n++] = '\n'; ADD(eq->presets[p].label); }
            if (eq->custom_id != 0xffff) { opts[n++] = '\n'; ADD("Custom"); }
        } else {
            if (s->kind == SK_APO) { ADD("Off"); }
            for (unsigned o = 0; o < s->n_opts; o++) {
                if (n) opts[n++] = '\n';
                ADD(s->opts[o].label);
            }
        }
        #undef ADD
        opts[n] = 0;
        w->row = box(parent);
        lv_obj_set_style_pad_row(w->row, 4, 0);
        if (s->kind != SK_EQ_PRESET) text(w->row, s->label, &lv_font_montserrat_14, C_DIM);   /* the card says it */
        w->ctl = lv_dropdown_create(w->row);
        lv_dropdown_set_options(w->ctl, opts);
        lv_obj_set_width(w->ctl, lv_pct(100));
        style_dropdown(w->ctl);
        lv_obj_add_event_cb(w->ctl, on_dropdown, LV_EVENT_VALUE_CHANGED, ud);
        break;
    }
    case SK_TOGGLE: {
        lv_obj_t *l;
        w->row = row(parent, s->label, &l);
        lv_obj_set_width(l, W - 16 - 16 - 58);
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
        w->ctl = lv_switch_create(w->row);
        lv_obj_set_size(w->ctl, 50, 28);
        lv_obj_align(w->ctl, LV_ALIGN_RIGHT_MID, 0, 0);
        lv_obj_set_style_bg_color(w->ctl, lv_color_hex(C_GOOD), LV_PART_INDICATOR | LV_STATE_CHECKED);
        lv_obj_add_event_cb(w->ctl, on_switch, LV_EVENT_VALUE_CHANGED, ud);
        break;
    }
    case SK_RANGE: {
        int step = s->step ? s->step : 1;
        w->row = box(parent);
        lv_obj_set_style_pad_row(w->row, 4, 0);
        w->aux = text(w->row, s->label, &lv_font_montserrat_14, C_DIM);
        w->ctl = lv_slider_create(w->row);
        lv_slider_set_range(w->ctl, 0, (s->max - s->min) / step);
        lv_obj_set_width(w->ctl, lv_pct(90));
        lv_obj_set_style_margin_left(w->ctl, 10, 0);
        lv_obj_set_style_margin_bottom(w->ctl, 6, 0);
        lv_obj_add_event_cb(w->ctl, on_range, LV_EVENT_VALUE_CHANGED, ud);
        lv_obj_add_event_cb(w->ctl, on_range, LV_EVENT_RELEASED, ud);
        lv_obj_add_event_cb(w->ctl, on_range, LV_EVENT_PRESS_LOST, ud);
        /* Only the knob moves it: a finger landing on the track to scroll the page changes nothing. */
        lv_obj_add_flag(w->ctl, LV_OBJ_FLAG_ADV_HITTEST);
        lv_obj_set_ext_click_area(w->ctl, 10);
        break;
    }
    case SK_EQ_BANDS:
        w->row = box(parent);
        build_eq(w->row);
        break;
    case SK_INFO:
    default:
        w->row = row(parent, s->label, 0);
        lv_obj_set_style_min_height(w->row, 20, 0);
        lv_obj_set_style_text_font(lv_obj_get_child(w->row, 0), &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lv_obj_get_child(w->row, 0), lv_color_hex(C_DIM), 0);
        w->ctl = text(w->row, "", &lv_font_montserrat_14, C_TEXT);
        lv_obj_align(w->ctl, LV_ALIGN_RIGHT_MID, 0, 0);
        break;
    }
}

static void on_change_headset(lv_event_t *e) { (void)e; picker_show(1); }

static void refresh(void);

/* Only the open page exists: everything on screen, shown or hidden, costs LVGL time on every
 * scroll frame. Called from tick(), never from inside a tap on the page being replaced. */
static void page_show(int p)
{
    s_page_cur = p;
    s_built_page = -1;                    /* rebuilt by refresh() */
    lv_obj_scroll_to_y(s_scr, 0, LV_ANIM_OFF);
    s_link.state_seq++;
    refresh();
}

static void on_nav(lv_event_t *e) { s_page_req = (int)(uintptr_t)lv_event_get_user_data(e); }

/* A sub-page's title bar: back button and title. */
static void page_bar(lv_obj_t *page, const char *title)
{
    lv_obj_t *bar = lv_obj_create(page);
    lv_obj_set_size(bar, W - 16, 44);
    lv_obj_set_style_bg_opa(bar, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *back = lv_button_create(bar);
    lv_obj_set_size(back, 44, 40);
    lv_obj_set_style_bg_color(back, lv_color_hex(C_CTRL), 0);
    lv_obj_set_style_radius(back, 10, 0);
    lv_obj_set_style_shadow_width(back, 0, 0);
    lv_obj_align(back, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_add_event_cb(back, on_nav, LV_EVENT_CLICKED, (void *)(uintptr_t)PAGE_MAIN);
    lv_obj_center(text(back, LV_SYMBOL_LEFT, &lv_font_montserrat_16, C_TEXT));
    lv_obj_t *t = text(bar, title, &lv_font_montserrat_24, C_TEXT);
    lv_obj_align(t, LV_ALIGN_LEFT_MID, 56, 0);
}

/* A row on the main page that opens a sub-page: "Equalizer   Acoustic >". */
static lv_obj_t *nav_row(lv_obj_t *parent, const char *label, int page)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, lv_pct(100), 40);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(b, lv_color_hex(C_SEL), LV_STATE_PRESSED);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_radius(b, 8, 0);
    lv_obj_set_style_pad_hor(b, 4, 0);
    lv_obj_t *l = text(b, label, &lv_font_montserrat_16, C_TEXT);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *arrow = text(b, LV_SYMBOL_RIGHT, &lv_font_montserrat_14, C_DIM);
    lv_obj_align(arrow, LV_ALIGN_RIGHT_MID, 0, 0);
    s_nav_val[page] = text(b, "", &lv_font_montserrat_14, C_DIM);
    lv_obj_align(s_nav_val[page], LV_ALIGN_RIGHT_MID, -20, 0);
    lv_obj_add_event_cb(b, on_nav, LV_EVENT_CLICKED, (void *)(uintptr_t)page);
    s_nav[page] = b;
    return b;
}

static void build_body(void)
{
    lv_obj_clean(s_body);
    for (unsigned i = 0; i < MAX_SETTINGS; i++) {
        s_w[i].row = s_w[i].ctl = s_w[i].aux = 0;
        s_w[i].seg = 0;
    }
    s_eq_box = s_eq_val = s_eq_note = s_about = s_nav_card = 0;
    for (unsigned i = 0; i < 10; i++) s_eq_sl[i] = 0;
    for (int c = 0; c < CARD_COUNT; c++) s_card[c] = s_card_outer[c] = 0;
    for (int p = 0; p < PAGE_COUNT; p++) s_page[p] = s_nav[p] = s_nav_val[p] = 0;
    if (s_built != D.model) s_page_cur = PAGE_MAIN;    /* another model: start from the main page */
    s_built = D.model;
    s_built_page = s_page_cur;

    lv_obj_t *page = s_page[s_page_cur] = box(s_body);
    lv_obj_set_width(page, W);
    lv_obj_set_flex_align(page, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(page, 6, 0);
    if (s_page_cur == PAGE_EQ) {
        page_bar(page, "Equalizer");
        s_card[CARD_EQ] = card(page, 0, &s_card_outer[CARD_EQ]);
        s_eq_note = text(s_card[CARD_EQ], "Connect both earbuds to change the equalizer.", &lv_font_montserrat_14, C_DIM);
        lv_label_set_long_mode(s_eq_note, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(s_eq_note, lv_pct(100));
    } else if (s_page_cur == PAGE_SETTINGS) {
        page_bar(page, "Settings");
        s_card[CARD_GENERAL] = card(page, 0, &s_card_outer[CARD_GENERAL]);
    } else {
        s_card[CARD_STATUS] = card(page, "BATTERY", &s_card_outer[CARD_STATUS]);
        s_card[CARD_SOUND] = card(page, "SOUND", &s_card_outer[CARD_SOUND]);
        s_nav_card = card(page, 0, 0);
        lv_obj_set_style_pad_all(s_nav_card, 4, 0);
        lv_obj_set_style_pad_row(s_nav_card, 0, 0);
        nav_row(s_nav_card, "Equalizer", PAGE_EQ);
        nav_row(s_nav_card, "Settings", PAGE_SETTINGS);
        s_card[CARD_ABOUT] = card(page, "ABOUT", &s_card_outer[CARD_ABOUT]);
    }
    for (unsigned i = 0; i < s_built->n_settings && i < MAX_SETTINGS; i++)
        if (s_card[card_of(&s_built->settings[i])]) build_setting(i);

    if (s_card[CARD_ABOUT]) {
        s_about = text(s_card[CARD_ABOUT], "", &lv_font_montserrat_14, C_DIM);
        lv_label_set_long_mode(s_about, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(s_about, lv_pct(100));
        button(s_card[CARD_ABOUT], "Change headset model", C_CTRL, on_change_headset, 0);
        lv_obj_t *foot = text(s_card[CARD_ABOUT], "OpenSCQ30 port for iPod nano. GPL-3.0.", &lv_font_montserrat_14, C_DIM);
        lv_label_set_long_mode(foot, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(foot, lv_pct(100));
    }
}

static void refresh_setting(unsigned i, unsigned *shown)
{
    const scq_setting_t *s = &s_built->settings[i];
    widget_t *w = &s_w[i];
    int vis = scq_dev_visible(&D, s);
    if (s->kind == SK_INFO && starts(s->id, "IsCharging") && battery_of(s)) vis = 0;   /* shown as an icon */
    if (s->kind == SK_EQ_PRESET || s->kind == SK_EQ_BANDS) vis = scq_dev_has(&D, s) && scq_dev_eq_available(&D);
    if (vis) shown[card_of(s)]++;                    /* counted for every page: the main page's rows */
    if (!w->row) return;                             /* not on the open page */
    show(w->row, vis);
    if (!vis) return;
    int v = scq_dev_get(&D, s);
    char t[48];
    switch (s->kind) {
    case SK_SELECT:
        if (w->seg) {
            if (v >= 0 && (unsigned)v < s->n_opts) {
                if (!lv_buttonmatrix_has_button_ctrl(w->ctl, (uint32_t)v, LV_BUTTONMATRIX_CTRL_CHECKED))
                    lv_buttonmatrix_set_button_ctrl(w->ctl, (uint32_t)v, LV_BUTTONMATRIX_CTRL_CHECKED);
            } else {
                lv_buttonmatrix_clear_button_ctrl_all(w->ctl, LV_BUTTONMATRIX_CTRL_CHECKED);
            }
            break;
        }
        /* fall through */
    case SK_APO:
        if (v >= 0 && !lv_dropdown_is_open(w->ctl)) lv_dropdown_set_selected(w->ctl, (uint32_t)v);
        break;
    case SK_EQ_PRESET:
        if (!lv_dropdown_is_open(w->ctl)) {
            unsigned n = *s_built->eq->n_presets;
            if (v >= 0) lv_dropdown_set_selected(w->ctl, (uint32_t)v);
            else if (s_built->eq->custom_id != 0xffff) lv_dropdown_set_selected(w->ctl, n);
        }
        break;
    case SK_TOGGLE:
        if (!pressed(w->ctl)) {
            if (v > 0) lv_obj_add_state(w->ctl, LV_STATE_CHECKED);
            else lv_obj_remove_state(w->ctl, LV_STATE_CHECKED);
        }
        break;
    case SK_RANGE:
        if (!pressed(w->ctl) && v >= s->min) {
            lv_slider_set_value(w->ctl, (v - s->min) / (s->step ? s->step : 1), LV_ANIM_OFF);
            lv_snprintf(t, sizeof t, "%s  %d", s->label, v);
            label_set(w->aux, t);
        }
        break;
    case SK_EQ_BANDS: {
        int16_t bands[10] = { 0 };
        unsigned n = scq_dev_get_eq(&D, bands);
        int sc = band_scale(), any_pressed = 0;
        for (unsigned b = 0; b < 10 && s_eq_sl[b]; b++) if (pressed(s_eq_sl[b])) any_pressed = 1;
        if (any_pressed) break;
        for (unsigned b = 0; b < 10 && s_eq_sl[b]; b++) {
            int x = b < n ? bands[b] : 0;
            if (x < s_built->eq->edit_min) x = s_built->eq->edit_min;
            if (x > s_built->eq->edit_max) x = s_built->eq->edit_max;
            s_custom[b] = (int16_t)x;
            lv_slider_set_value(s_eq_sl[b], x / sc, LV_ANIM_OFF);
        }
        break;
    }
    case SK_INFO:
    default: {
        scq_dev_text(&D, s, t, sizeof t);
        const char *shown_text = t[0] ? t : "-";
        if (str_eq(t, "true")) shown_text = "Yes";
        else if (str_eq(t, "false")) shown_text = "No";
        if (s->info == INFO_LEVEL) {                     /* "4/5" -> "80%", with the charging icon */
            unsigned a = 0, b = 0, k = 0;
            while (t[k] >= '0' && t[k] <= '9') a = a * 10 + (unsigned)(t[k++] - '0');
            if (t[k] == '/') {
                k++;
                while (t[k] >= '0' && t[k] <= '9') b = b * 10 + (unsigned)(t[k++] - '0');
            }
            const scq_setting_t *c = charging_of(s);
            int chg = c && scq_dev_has(&D, c) && scq_dev_get(&D, c) > 0;
            if (b && a <= b) {
                char pct[24];
                lv_snprintf(pct, sizeof pct, "%s%u%%", chg ? LV_SYMBOL_CHARGE "  " : "", a * 100 / b);
                label_set(w->ctl, pct);
                break;
            }
        }
        label_set(w->ctl, shown_text);
        break;
    }
    }
}

/* ---- the headset picker ------------------------------------------------------------------------- */
static lv_obj_t *s_pick_btn[64];

static void on_pick(lv_event_t *e)
{
    unsigned i = (unsigned)(uintptr_t)lv_event_get_user_data(e);
    if (i >= scq_model_count) return;
    const scq_model_t *m = scq_models[i];
    if (s_bd_known) saved_put(s_bd, m);   /* connected now, or the last ones: saved for them */
    else s_pending = m;                   /* nothing known yet: for the next headphones that connect */
    use_model(hb_bt(), m);
    picker_show(0);
}

static void on_pick_cancel(lv_event_t *e) { (void)e; picker_show(0); }

static void build_picker(lv_obj_t *scr)
{
    static uint8_t order[64];
    unsigned n = scq_model_count < 64 ? scq_model_count : 64;
    s_picker = box(scr);
    lv_obj_set_width(s_picker, W - 16);
    lv_obj_set_style_pad_row(s_picker, 6, 0);
    lv_obj_t *title = text(s_picker, "Choose your headset", &lv_font_montserrat_24, C_TEXT);
    lv_label_set_long_mode(title, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(title, lv_pct(100));
    s_picker_sub = text(s_picker, "", &lv_font_montserrat_14, C_DIM);
    lv_label_set_long_mode(s_picker_sub, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_picker_sub, lv_pct(100));
    s_picker_cancel = button(s_picker, "Cancel", C_CTRL, on_pick_cancel, 0);

    /* by name */
    for (unsigned i = 0; i < n; i++) order[i] = (uint8_t)i;
    for (unsigned i = 1; i < n; i++) {
        uint8_t k = order[i];
        unsigned j = i;
        while (j > 0) {
            const char *a = scq_models[order[j - 1]]->name, *b = scq_models[k]->name;
            while (*a && *a == *b) { a++; b++; }
            if ((unsigned char)*a <= (unsigned char)*b) break;
            order[j] = order[j - 1];
            j--;
        }
        order[j] = k;
    }
    lv_obj_t *list = card(s_picker, 0, 0);
    lv_obj_set_style_pad_all(list, 4, 0);
    lv_obj_set_style_pad_row(list, 2, 0);
    for (unsigned k = 0; k < n; k++) {
        unsigned i = order[k];
        /* One object per entry (a clickable label: name, then the code in grey), drawn with no
         * background until pressed or chosen: the list is long, and every object costs scroll time. */
        char t[80];
        lv_snprintf(t, sizeof t, "%s\n#8e8e93 %s#", scq_models[i]->name, scq_models[i]->code);
        lv_obj_t *b = text(list, "", &lv_font_montserrat_16, C_TEXT);
        lv_label_set_recolor(b, true);
        lv_label_set_text(b, t);
        lv_label_set_long_mode(b, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(b, lv_pct(100));
        lv_obj_set_style_pad_all(b, 6, 0);
        lv_obj_set_style_radius(b, 8, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_set_style_bg_color(b, lv_color_hex(C_SEL), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_CHECKED);
        lv_obj_set_style_bg_color(b, lv_color_hex(C_ACCENT), LV_STATE_CHECKED);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(b, on_pick, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        s_pick_btn[i] = b;
    }
    lv_obj_t *foot = text(s_picker, "Not listed? OpenSCQ30 does not support it yet.", &lv_font_montserrat_14, C_DIM);
    lv_label_set_long_mode(foot, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(foot, lv_pct(100));
}

static void refresh(void);

static void picker_show(int on)
{
    s_picking = on;
    if (on && !s_picker) build_picker(s_scr);
    if (!on && s_picker) {                /* the 41 entries cost scroll time on every page: gone */
        lv_obj_delete_async(s_picker);    /* maybe inside one of its own taps */
        s_picker = s_picker_sub = s_picker_cancel = 0;
        for (unsigned i = 0; i < 64; i++) s_pick_btn[i] = 0;
    }
    if (on) {
        lv_label_set_text(s_picker_sub, s_have_dev ?
            "Which Soundcore model are the connected headphones? This is remembered for them." : s_bd_known ?
            "Which Soundcore model are your headphones? This is remembered for them." :
            "Which Soundcore model are your headphones? It is used for the next ones you connect.");
        show(s_picker_cancel, s_model != 0);
        for (unsigned i = 0; i < scq_model_count && i < 64; i++) {
            if (!s_pick_btn[i]) continue;
            if (scq_models[i] == s_model) lv_obj_add_state(s_pick_btn[i], LV_STATE_CHECKED);
            else lv_obj_remove_state(s_pick_btn[i], LV_STATE_CHECKED);
        }
    }
    show(s_picker, on);
    show(s_hdr, !on);
    if (on) show(s_body, 0);
    lv_obj_scroll_to_y(s_scr, 0, LV_ANIM_OFF);
    s_link.state_seq++;
    refresh();
}

/* ---- presentation --------------------------------------------------------------------------------- */
static const char *err_text(void)
{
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

/* The serial number of most models starts with the model's digits ("3955..." for A3955). A hint
 * only: some models share a family (A3027 / A3030) and a few serials carry other digits. */
static const scq_model_t *serial_hint(void)
{
    const scq_setting_t *s = scq_dev_setting(&D, "SerialNumber");
    char t[40], code[8];
    if (!s || !scq_dev_has(&D, s)) return 0;
    scq_dev_text(&D, s, t, sizeof t);
    for (int i = 0; i < 4; i++) if (t[i] < '0' || t[i] > '9') return 0;
    code[0] = 'A';
    for (int i = 0; i < 4; i++) code[i + 1] = t[i];
    code[5] = 0;
    const scq_model_t *m = scq_model_by_code(code);
    if (!m || m == D.model) return 0;
    for (int i = 0; i < 4; i++) if (D.model->code[i + 1] != code[i + 1]) return m;
    return 0;
}

static void refresh(void)
{
    const hb_bt_api_t *bt = hb_bt();
    int ready = bt && s_model && !s_picking && s_st.phase == HB_BT_OPEN && D.valid;
    static char sub[160];

    show(s_change_btn, 0);
    lv_label_set_text(lv_obj_get_child(s_change_btn, 0), "Change headset model");
    if (s_picking) {
        show(s_body, 0);
        return;
    }
    if (!bt) {
        lv_label_set_text(s_status, "Update NanoApps");
        lv_label_set_text(s_sub, "OpenSCQ30 needs NanoApps 1.1.5 or later (Bluetooth serial support).");
        show(s_retry, 0);
    } else if (!s_st.device) {
        lv_label_set_text(s_status, "No headphones");
        if (s_model) {
            lv_snprintf(sub, sizeof sub, "Headset: %s (%s)\n\nConnect it in Settings > Bluetooth, then come back here.",
                        s_model->name, s_model->code);
            lv_label_set_text(s_sub, sub);
        } else {
            lv_label_set_text(s_sub, "No headset chosen yet.\n\nConnect your Soundcore headphones in Settings > Bluetooth, then come back here.");
        }
        lv_label_set_text(lv_obj_get_child(s_change_btn, 0), s_model ? "Change headset model" : "Choose headset model");
        show(s_change_btn, 1);
        show(s_retry, 0);
    } else if (ready) {
        const scq_model_t *hint = serial_hint();
        lv_label_set_text(s_status, s_model->name);
        if (hint) {
            lv_snprintf(sub, sizeof sub, "Connected. The serial number suggests a %s (%s): change the model below if controls do not work.",
                        hint->name, hint->code);
            lv_label_set_text(s_sub, sub);
        } else {
            lv_label_set_text(s_sub, s_save_failed ? "Connected (the model choice could not be saved)." : "Connected");
        }
        show(s_retry, 0);
    } else if (s_gave_up || s_st.phase == HB_BT_FAILED || s_st.phase == HB_BT_IDLE) {
        int starting = s_st.phase == HB_BT_IDLE && !s_gave_up;
        lv_label_set_text(s_status, s_model ? s_model->name : "Not connected");
        if (s_mismatch || s_no_response) {
            lv_snprintf(sub, sizeof sub, s_mismatch ?
                "The headphones answer, but not as a %s does. Is that the right model?" :
                "No answer from the headphones. Is %s the right model?", s_model->name);
            lv_label_set_text(s_sub, sub);
            show(s_change_btn, 1);
        } else {
            lv_label_set_text(s_sub, starting ? "Starting..." : err_text());
        }
        show(s_retry, !starting);
    } else {
        const char *step = s_st.phase <= HB_BT_SDP_QUERY ? "Finding the control service..." :
                           s_st.phase <= HB_BT_RFC_SETUP ? "Opening the control channel..." : "Reading settings...";
        lv_label_set_text(s_status, s_model ? s_model->name : "Connecting");
        lv_label_set_text(s_sub, step);
        show(s_retry, 0);
    }
    show(s_body, ready);
    if (!ready) {
        show(s_hdr, 1);                                  /* the status replaces whichever page was up */
        return;
    }

    if (s_built != D.model || s_built_page != s_page_cur) build_body();
    show(s_hdr, s_page_cur == PAGE_MAIN);
    unsigned shown[CARD_COUNT] = { 0 };
    for (unsigned i = 0; i < s_built->n_settings && i < MAX_SETTINGS; i++) refresh_setting(i, shown);
    shown[CARD_ABOUT]++;                                  /* always: the model button */
    if (s_built->eq && !scq_dev_eq_available(&D)) { show(s_eq_note, 1); shown[CARD_EQ]++; }
    else show(s_eq_note, 0);
    for (unsigned c = 0; c < CARD_COUNT; c++) show(s_card_outer[c], shown[c] != 0);
    show(s_nav[PAGE_EQ], shown[CARD_EQ] != 0);
    show(s_nav[PAGE_SETTINGS], shown[CARD_GENERAL] != 0);
    show(s_nav_card, shown[CARD_EQ] || shown[CARD_GENERAL]);
    if (s_nav_val[PAGE_EQ]) {
        const scq_setting_t *pre = scq_dev_setting(&D, "PresetEqualizerProfile");
        int v = pre && scq_dev_has(&D, pre) ? scq_dev_get(&D, pre) : -2;
        label_set(s_nav_val[PAGE_EQ], v >= 0 ? s_built->eq->presets[v].label : v == -1 ? "Custom" : "");
    }
    if (s_about) {
        char about[160];
        lv_snprintf(about, sizeof about, "%s (%s)\nRFCOMM channel %d (%s)\nPackets %u  acks %u  failed %u",
            s_model->name, s_model->code, (int)s_st.channel, s_st.match == 0 ? "Soundcore" : "serial port",
            s_link.rx_packets, s_link.acks, s_link.req_failures);
        label_set(s_about, about);
    }
}

static void on_retry(lv_event_t *e)
{
    (void)e;
    reset_attempts();
    s_link.state_seq++;
}

/* ---- build ---------------------------------------------------------------------------------------- */
static void build(lv_obj_t *scr)
{
    s_scr = scr;
    lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(scr, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_top(scr, 10, 0);
    lv_obj_set_style_pad_bottom(scr, 24, 0);
    lv_obj_set_style_pad_row(scr, 6, 0);
    lv_obj_set_scroll_dir(scr, LV_DIR_VER);
    /* The theme fades the scrollbar in with a style for the SCROLLED state. Entering and leaving
     * that state (each drag) makes LVGL restyle the whole page: with NanoApps' object checks that
     * froze the nano for most of a second at the start and end of every scroll. Without the
     * style, the state change costs nothing. */
    lv_obj_remove_style(scr, NULL, LV_PART_SCROLLBAR | LV_STATE_SCROLLED);

    s_hdr = box(scr);
    lv_obj_set_width(s_hdr, W - 16);
    s_status = text(s_hdr, "Connecting", &lv_font_montserrat_24, C_TEXT);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_status, lv_pct(100));
    s_sub = text(s_hdr, "", &lv_font_montserrat_14, C_DIM);
    lv_label_set_long_mode(s_sub, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_sub, lv_pct(100));
    s_retry = button(s_hdr, "Try Again", C_ACCENT, on_retry, 0);
    s_change_btn = button(s_hdr, "Change headset model", C_CTRL, on_change_headset, 0);
    show(s_retry, 0);
    show(s_change_btn, 0);

    s_body = box(scr);
    lv_obj_set_width(s_body, W);
    lv_obj_set_flex_align(s_body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_body, 6, 0);
    show(s_body, 0);

}

/* ---- tick ----------------------------------------------------------------------------------------- */
static uint32_t s_last_ui;
static uint32_t s_last_sig = 0xffffffffu, s_seq = 0xffffffffu;

static void tick(void)
{
    const hb_bt_api_t *bt = hb_bt();
    uint32_t now = hb_time_uptime_ms();
    if (bt) link_tick(bt, now);
    if (s_page_req >= 0) {
        int p = s_page_req;
        s_page_req = -1;
        page_show(p);
    }
    if ((int32_t)(now - s_last_ui) < 100) return;      /* the page needs 10 Hz, not the frame rate */
    s_last_ui = now;
    uint32_t sig = (uint32_t)s_st.phase | (uint32_t)s_st.err << 8 | (uint32_t)s_st.device << 16 |
                   (uint32_t)s_gave_up << 17 | (uint32_t)s_no_response << 18 | (uint32_t)(bt != 0) << 19 |
                   (uint32_t)s_mismatch << 20 | (uint32_t)s_picking << 21;
    if (s_link.state_seq != s_seq || sig != s_last_sig) {
        s_seq = s_link.state_seq;
        s_last_sig = sig;
        refresh();
    }
}

HB_APP_ENTRY(payload_entry)
{
    hb_trace_init();
    hb_trace_log("SCQAPP  ", 2, 0);
    services_init();
    saved_load();
    if (s_n_saved) {                      /* until a headset connects: the one chosen most recently */
        for (int i = 0; i < 6; i++) s_bd[i] = s_saved[0].bd[i];
        s_bd_known = 1;
        s_model = s_saved[0].model;
    }
    const hb_bt_api_t *bt = hb_bt();
    scq_pipe_t pipe = { pipe_write, pipe_read, (void *)bt };
    scq_link_init(&s_link, &pipe, s_model ? s_model : scq_models[0]);
    /* Start from a new session: a link left from an earlier visit may have gone stale while the nano
     * slept. The channel is remembered, so reconnecting skips the service lookup. */
    if (bt) bt->close();
    build(lv_screen_active());
    refresh();
    hb_lv_set_frame_cb(tick);
}
