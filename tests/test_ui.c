/*
 * The app on a PC: app/openscq30/scq_app.c with NanoApps' LVGL, a fake hb_bt that answers with the
 * packets from OpenSCQ30's tests for one model, and hb_fs on a local folder. Taps through the picker,
 * every switch and segmented control, an equalizer band, "Change headset model", a reconnect, a new
 * headset and a silent one, checking what is sent and saved; writes screenshots (.ppm) as it goes.
 *
 *   make ui                          every model that has a test case (needs .nanoapps: ./install.sh --build-only)
 *   build/test_ui A3955 DIR [HEIGHT] one model; HEIGHT > 432 renders more of the page at once
 *   build/test_ui A3955 DIR 432 bench   time finger drags on the main page (frame time, objects)
 *   build/test_ui A3955 DIR 432 bench-picker   the same on the headset picker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include "test_cases.h"

#include "scq_app.c"

/* ---- stubs ---- */
static uint32_t sim_ms = 1000;
uint32_t hb_time_uptime_ms(void) { return sim_ms; }
void hb_trace_init(void) {}
void hb_trace_log(const char *tag, uint32_t a, uint32_t b) { (void)tag; (void)a; (void)b; }
static void (*frame_cb)(void);
void hb_lv_set_frame_cb(void (*cb)(void)) { frame_cb = cb; }
void hb_bt_uuid16(hb_bt_service_t *s, uint16_t u) { memset(s, 0, sizeof *s); s->uuid[2] = u >> 8; s->uuid[3] = u; }

static char fsroot[512];
static void fpath(char *o, const char *p) { snprintf(o, 600, "%s%s", fsroot, p); }
uint32_t hb_fs_read(const char *path, void *buf, uint32_t max)
{
    char p[600]; fpath(p, path);
    FILE *f = fopen(p, "rb"); if (!f) return 0;
    uint32_t n = fread(buf, 1, max, f); fclose(f); return n;
}
bool hb_fs_write(const char *path, const void *d, uint32_t n)
{
    char p[600]; fpath(p, path);
    FILE *f = fopen(p, "wb"); if (!f) return false;
    fwrite(d, 1, n, f); fclose(f); return true;
}
bool hb_fs_mkdir(const char *path)
{
    char p[600], cmd[700]; fpath(p, path);
    snprintf(cmd, sizeof cmd, "mkdir -p '%s'", p); return system(cmd) == 0;
}

/* ---- fake headset ---- */
static const tc_case_t *hs_case;
static int hs_checksum = 1, hs_phase = HB_BT_IDLE, hs_open_in, hs_device = 1, hs_silent;
static uint8_t hs_bd[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
static uint8_t rxq[1 << 16]; static unsigned rxn;
static unsigned sent_count; static uint8_t sent_last[2];
static char sent_log[8192]; static unsigned sent_log_n;

static void hs_send(uint8_t c0, uint8_t c1, const uint8_t *b, unsigned n)
{
    unsigned len = 9 + n + (hs_checksum ? 1 : 0), s = rxn;
    uint8_t h[9] = { 0x09, 0xff, 0, 0, 1, c0, c1, (uint8_t)len, (uint8_t)(len >> 8) };
    memcpy(rxq + rxn, h, 9); rxn += 9;
    if (n) memcpy(rxq + rxn, b, n);
    rxn += n;
    if (hs_checksum) { uint8_t c = 0; for (unsigned i = s; i < rxn; i++) c += rxq[i]; rxq[rxn++] = c; }
}
static void bt_poll(void) { if (hs_phase == HB_BT_SDP_QUERY && --hs_open_in <= 0) hs_phase = HB_BT_OPEN; }
static int bt_open(const hb_bt_service_t *s, int n) { (void)s; (void)n; hs_phase = HB_BT_SDP_QUERY; hs_open_in = 5; return 0; }
static void bt_close(void) { hs_phase = HB_BT_IDLE; rxn = 0; }
static void bt_status(hb_bt_status_t *st)
{
    memset(st, 0, sizeof *st); st->size = sizeof *st;
    st->phase = hs_device ? hs_phase : HB_BT_IDLE; st->device = hs_device; st->channel = 12; st->match = 0;
    memcpy(st->bd, hs_bd, 6);
}
static int bt_write(const void *d, unsigned n)
{
    const uint8_t *p = d;
    if (hs_phase != HB_BT_OPEN) return HB_BT_E_NOT_OPEN;
    if (n > HB_BT_MAX_WRITE) return HB_BT_E_TOO_BIG;
    sent_count++; sent_last[0] = p[5]; sent_last[1] = p[6];
    sent_log_n += snprintf(sent_log + sent_log_n, sizeof sent_log - sent_log_n, "%02x%02x(%u) ", p[5], p[6], n);
    if (hs_silent) return 0;
    unsigned body = n - 9 - (hs_checksum ? 1 : 0);
    if (body == 0) {                                   /* a request: answer from the test case */
        for (unsigned i = 0; i < hs_case->n_resp; i++)
            if (hs_case->resp[i].c0 == p[5] && hs_case->resp[i].c1 == p[6]) {
                hs_send(p[5], p[6], hs_case->resp[i].data, hs_case->resp[i].len); return 0;
            }
        hs_send(p[5], p[6], 0, 0);
        return 0;
    }
    hs_send(p[5], p[6], 0, 0);                          /* ack */
    return 0;
}
static int bt_read(void *b, unsigned cap)
{
    unsigned n = rxn < cap ? rxn : cap; if (n > 37) n = 37;
    memcpy(b, rxq, n); memmove(rxq, rxq + n, rxn - n); rxn -= n; return (int)n;
}
static const hb_bt_api_t fake = { HB_BT_API_MAGIC, HB_BT_API_VERSION, sizeof(hb_bt_api_t),
    bt_poll, bt_open, bt_close, bt_status, bt_write, bt_read };
const hb_bt_api_t *hb_bt(void) { return &fake; }

/* ---- display, input ---- */
#define DW 240
static int DH = 432;
static uint32_t *fb;
static int ptr_down, ptr_x, ptr_y;
static uint32_t tick_cb(void) { return sim_ms; }
static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    uint32_t *s = (uint32_t *)px;
    for (int y = a->y1; y <= a->y2; y++)
        for (int x = a->x1; x <= a->x2; x++) fb[y * DW + x] = *s++;
    lv_display_flush_ready(d);
}
static void ptr_read(lv_indev_t *i, lv_indev_data_t *d)
{
    (void)i; d->point.x = ptr_x; d->point.y = ptr_y; d->state = ptr_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}
static void frames(unsigned ms)
{
    for (unsigned t = 0; t < ms; t += 16) { sim_ms += 16; lv_timer_handler(); if (frame_cb) frame_cb(); }
    lv_refr_now(NULL);
}
static void shot(const char *name)
{
    char p[600];
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(NULL);
    snprintf(p, sizeof p, "%s/%s.ppm", fsroot, name);
    FILE *f = fopen(p, "wb"); fprintf(f, "P6 %d %d 255\n", DW, DH);
    for (int i = 0; i < DW * DH; i++) { uint32_t c = fb[i]; fputc(c >> 16 & 255, f); fputc(c >> 8 & 255, f); fputc(c & 255, f); }
    fclose(f);
}
/* tap the centre of an object (scrolled into view first) */
static int tap_at(int x, int y)
{
    ptr_x = x; ptr_y = y; ptr_down = 1; frames(100); ptr_down = 0; frames(200);
    return 1;
}
static int tap(lv_obj_t *o)
{
    if (!o) return 0;
    lv_obj_scroll_to_view_recursive(o, LV_ANIM_OFF); frames(50);
    lv_area_t a; lv_obj_get_coords(o, &a);
    return tap_at((a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2);
}
static void tap_seg(lv_obj_t *m, unsigned idx, unsigned count)
{
    lv_obj_scroll_to_view_recursive(m, LV_ANIM_OFF); frames(50);
    lv_area_t a; lv_obj_get_coords(m, &a);
    int w = (a.x2 - a.x1) / (int)count;
    tap_at(a.x1 + w * (int)idx + w / 2, (a.y1 + a.y2) / 2);
}

/* Go to a page the way a finger would: back to the main page, then its row. */
static void goto_page(int p)
{
    if (s_page_cur == p) return;
    if (s_page_cur != PAGE_MAIN) {
        lv_obj_t *bar = lv_obj_get_child(s_page[s_page_cur], 0);
        tap(lv_obj_get_child(bar, 0));
        frames(100);
    }
    if (p != PAGE_MAIN) tap(s_nav[p]);
    frames(200);
}

static int page_of(const scq_setting_t *s)
{
    return s->cat == CAT_EQ ? PAGE_EQ : s->cat == CAT_GENERAL ? PAGE_SETTINGS : PAGE_MAIN;
}

static unsigned count_objs(lv_obj_t *o)
{
    unsigned n = 1;
    for (unsigned i = 0; i < lv_obj_get_child_count(o); i++) n += count_objs(lv_obj_get_child(o, i));
    return n;
}

static double now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

/* Drag the main page with the touch input, as a finger would: flicks up and down, 5 px a frame,
 * then let go and let it coast. Times every frame (input, scrolling, layout, drawing). */
static void bench(const char *code)
{
    int n_drags = getenv("BENCH_DRAGS") ? atoi(getenv("BENCH_DRAGS")) : 6;
    double total = 0, worst = 0;
    int frames_n = 0;
    for (int d = 0; d < n_drags; d++) {
        int up = d % 2 == 0;
        ptr_x = 200; ptr_y = up ? 380 : 60; ptr_down = 1;
        for (int f = 0; f < 70 + 40; f++) {
            if (f < 60) ptr_y += up ? -5 : 5;
            if (f == 60) ptr_down = 0;
            sim_ms += 16;
            double t0 = now_us();
            lv_timer_handler();
            if (frame_cb) frame_cb();
            double t = now_us() - t0;
            total += t; frames_n++;
            if (t > worst) worst = t;
        }
    }
    printf("%s bench: %u objects on screen; per frame: average %.0f us, worst %.0f us\n",
           code, count_objs(lv_screen_active()), total / frames_n, worst);
}

static const tc_case_t *find_case(const char *model)
{
    for (unsigned i = 0; i < tc_case_count; i++)
        if (!strcmp(tc_cases[i].model, model) && tc_cases[i].n_resp) return &tc_cases[i];
    return 0;
}

int main(int argc, char **argv)
{
    const char *code = argc > 1 ? argv[1] : "A3955";
    snprintf(fsroot, sizeof fsroot, "%s", argc > 2 ? argv[2] : "build/ui");
    DH = argc > 3 ? atoi(argv[3]) : 432;
    const scq_model_t *want = scq_model_by_code(code);
    hs_case = find_case(code);
    if (!want || !hs_case) { printf("%s: no model or no test case\n", code); return 2; }
    hs_checksum = !(want->flags & MF_NO_CHECKSUM);
    {
        char cmd[1100];
        snprintf(cmd, sizeof cmd, "rm -rf '%s' && mkdir -p '%s'", fsroot, fsroot);   /* start with nothing saved */
        if (system(cmd) != 0) return 2;
    }

    lv_init();
    lv_tick_set_cb(tick_cb);
    fb = calloc((size_t)DW * DH, 4);
    lv_display_t *d = lv_display_create(DW, DH);
    static uint32_t buf[DW * 64];
    lv_display_set_buffers(d, buf, NULL, sizeof buf, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(d, flush);
    lv_indev_t *in = lv_indev_create();
    lv_indev_set_type(in, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(in, ptr_read);

    lv_app_main();
    frames(500);
    int fails = 0;
#define EXPECT(c) do { if (!(c)) { printf("  FAIL %s: %s\n", code, #c); fails++; } } while (0)
    EXPECT(s_picking);
    EXPECT(sent_count == 0);
    shot("1_picker");
    if (argc > 4 && !strcmp(argv[4], "bench-picker")) { bench(code); return 0; }

    /* choose the model */
    unsigned mi = 0; while (scq_models[mi] != want) mi++;
    tap(s_pick_btn[mi]);
    frames(3000);
    EXPECT(!s_picking);
    EXPECT(s_model == want);
    EXPECT(D.valid);
    lv_obj_scroll_to_y(s_scr, 0, LV_ANIM_OFF);
    shot("2_page");
    if (argc > 4 && !strcmp(argv[4], "bench")) { bench(code); return 0; }
    EXPECT(s_page_cur == PAGE_MAIN);
    EXPECT(s_page[PAGE_EQ] == 0 && s_page[PAGE_SETTINGS] == 0);   /* built when opened */
    EXPECT(s_picker == 0);
    if (!lv_obj_has_flag(s_nav[PAGE_EQ], LV_OBJ_FLAG_HIDDEN)) {
        goto_page(PAGE_EQ); EXPECT(s_page_cur == PAGE_EQ); EXPECT(lv_obj_has_flag(s_hdr, LV_OBJ_FLAG_HIDDEN));
        shot("2_eq");
    }
    if (!lv_obj_has_flag(s_nav[PAGE_SETTINGS], LV_OBJ_FLAG_HIDDEN)) {
        goto_page(PAGE_SETTINGS); EXPECT(s_page_cur == PAGE_SETTINGS);
        shot("2_settings");
    }
    goto_page(PAGE_MAIN);
    EXPECT(s_page_cur == PAGE_MAIN && !lv_obj_has_flag(s_hdr, LV_OBJ_FLAG_HIDDEN));
    if (!D.valid) {
        printf("%s: not valid; sent %s; rx packets %u, mismatch %d no_response %d, bad cksum %u, case %s resp %u\n", code,
               sent_log, s_link.rx_packets, s_link.mismatch, s_link.no_response, s_link.rx.bad_checksum,
               hs_case->name, hs_case->n_resp);
        return 1;
    }
    char saved[200] = { 0 };
    hb_fs_read(HEADSETS_PATH, saved, sizeof saved - 1);
    EXPECT(!strcmp(saved, "11:22:33:44:55:66 ") || strstr(saved, code));
    printf("%s: saved \"%.*s\", requests: %s\n", code, (int)strcspn(saved, "\n"), saved, sent_log);

    /* a flick, then a tap while the page still coasts: stops the page, changes nothing */
    goto_page(PAGE_SETTINGS);
    if (s_page_cur == PAGE_SETTINGS) {
        lv_obj_t *sw = 0;
        unsigned si = 0;
        for (unsigned i = 0; i < s_built->n_settings && !sw; i++)
            if (s_w[i].ctl && s_built->settings[i].kind == SK_TOGGLE && scq_dev_visible(&D, &s_built->settings[i])) { sw = s_w[i].ctl; si = i; }
        if (sw) {
            lv_obj_scroll_to_y(s_scr, 0, LV_ANIM_OFF); frames(50);
            unsigned before = sent_count;
            int v = scq_dev_get(&D, &s_built->settings[si]);
            ptr_x = 200; ptr_y = 400; ptr_down = 1; frames(16);
            for (int k = 0; k < 8; k++) { ptr_y -= 25; frames(16); }
            ptr_down = 0; frames(32);                                  /* let go: coasting */
            int coasting = lv_obj_is_scrolling(s_scr);
            lv_area_t a; lv_obj_get_coords(sw, &a);
            if (a.y1 < 20) { lv_obj_scroll_to_view(sw, LV_ANIM_OFF); }
            lv_obj_get_coords(sw, &a);
            ptr_x = (a.x1 + a.x2) / 2; ptr_y = (a.y1 + a.y2) / 2;
            ptr_down = 1; frames(48); ptr_down = 0; frames(500);
            printf("%s: tap while coasting (coasting=%d): %s\n", code, coasting,
                   sent_count == before && scq_dev_get(&D, &s_built->settings[si]) == v ? "ignored" : "CHANGED A SETTING");
            EXPECT(!coasting || (sent_count == before && scq_dev_get(&D, &s_built->settings[si]) == v));
        }
        goto_page(PAGE_MAIN);
    }

    /* a scroll that starts on a slider's track, or a brush against it: the setting stays */
    for (unsigned i = 0; i < s_built->n_settings; i++) {
        const scq_setting_t *s = &s_built->settings[i];
        if (s->kind != SK_RANGE || !scq_dev_visible(&D, s)) continue;
        goto_page(page_of(s));
        if (!s_w[i].ctl) continue;
        lv_obj_scroll_to_view_recursive(s_w[i].ctl, LV_ANIM_OFF); frames(50);
        lv_area_t a; lv_obj_get_coords(s_w[i].ctl, &a);
        int v = scq_dev_get(&D, s);
        unsigned before = sent_count;
        int knob_x = a.x1 + (int)((lv_slider_get_value(s_w[i].ctl) - lv_slider_get_min_value(s_w[i].ctl)) * (a.x2 - a.x1) /
                     (lv_slider_get_max_value(s_w[i].ctl) - lv_slider_get_min_value(s_w[i].ctl) + 0.0));
        ptr_x = knob_x > a.x1 + (a.x2 - a.x1) / 2 ? a.x1 + 6 : a.x2 - 6;   /* far from the knob */
        ptr_y = (a.y1 + a.y2) / 2; ptr_down = 1; frames(32);
        for (int k = 0; k < 10; k++) { ptr_y -= 8; ptr_x += 2; frames(16); }
        ptr_down = 0; frames(500);
        /* and a brief touch on the track, away from the knob */
        lv_obj_scroll_to_view_recursive(s_w[i].ctl, LV_ANIM_OFF); frames(50);
        lv_obj_get_coords(s_w[i].ctl, &a);
        ptr_x = knob_x > a.x1 + (a.x2 - a.x1) / 2 ? a.x1 + 6 : a.x2 - 6;
        ptr_y = (a.y1 + a.y2) / 2; ptr_down = 1; frames(48); ptr_down = 0; frames(500);
        printf("%s: scroll from / touch on %s's track: %s\n", code, s->id,
               sent_count == before && scq_dev_get(&D, s) == v ? "unchanged" : "CHANGED");
        EXPECT(sent_count == before && scq_dev_get(&D, s) == v);
    }
    goto_page(PAGE_MAIN);

    /* every visible select / toggle: change it, watch a packet go */
    unsigned changed = 0, nopkt = 0;
    for (unsigned i = 0; i < s_built->n_settings; i++) {
        const scq_setting_t *s = &s_built->settings[i];
        widget_t *w = &s_w[i];
        if (scq_dev_visible(&D, s)) goto_page(page_of(s));
        if (!w->ctl || !scq_dev_visible(&D, s) || lv_obj_has_flag(w->row, LV_OBJ_FLAG_HIDDEN)) continue;
        unsigned before = sent_count;
        int v = scq_dev_get(&D, s), target;
        if (s->kind == SK_TOGGLE) { tap(w->ctl); target = !v; }
        else if (s->kind == SK_SELECT && w->seg) { target = (v + 1) % s->n_opts; tap_seg(w->ctl, (unsigned)target, s->n_opts); }
        else continue;
        frames(1500);
        changed++;
        if (sent_count == before) { nopkt++; printf("  %s: no packet for %s\n", code, s->id); }
        else if (scq_dev_get(&D, s) != target && scq_dev_visible(&D, s)) {
            printf("  FAIL %s: %s shows %d after tapping for %d\n", code, s->id, scq_dev_get(&D, s), target);
            fails++;
        }
    }
    printf("%s: %u controls tapped, %u sent nothing, link failures %u\n", code, changed, nopkt, s_link.req_failures);
    fails += (int)nopkt;

    /* equalizer: drag band 0 up */
    if (s_built->eq && s_built->eq->custom_id != 0xffff && scq_dev_eq_available(&D)) goto_page(PAGE_EQ);
    if (s_eq_sl[0] && s_page_cur == PAGE_EQ) {
        unsigned before = sent_count;
        lv_obj_scroll_to_view_recursive(s_eq_sl[0], LV_ANIM_OFF); frames(50);
        lv_area_t a; lv_obj_get_coords(s_eq_sl[0], &a);
        int mn = lv_slider_get_min_value(s_eq_sl[0]), mx = lv_slider_get_max_value(s_eq_sl[0]);
        int ky = a.y2 - (lv_slider_get_value(s_eq_sl[0]) - mn) * (a.y2 - a.y1) / (mx - mn);   /* the knob */
        ptr_x = (a.x1 + a.x2) / 2; ptr_y = ky; ptr_down = 1; frames(100);
        for (int y = ky; y < a.y2 - 4; y += 3) { ptr_y = y; frames(16); }
        ptr_down = 0; frames(1500);
        int16_t b[10]; scq_dev_get_eq(&D, b);
        const scq_setting_t *pre = scq_dev_setting(&D, "PresetEqualizerProfile");
        printf("%s: eq drag sent %u packet(s) (%02x%02x), band0 now %d, preset %d\n", code, sent_count - before,
               sent_last[0], sent_last[1], b[0], pre ? scq_dev_get(&D, pre) : -9);
        EXPECT(sent_count > before);
    }
    goto_page(PAGE_MAIN);
    lv_obj_scroll_to_y(s_scr, 0, LV_ANIM_OFF);
    frames(100);
    shot("3_after");

    /* change headset model -> picker with cancel; cancel returns */
    lv_obj_t *btn = 0;
    for (lv_obj_t *c = s_card[CARD_ABOUT]; c && !btn;) {
        for (unsigned k = 0; k < lv_obj_get_child_count(c); k++)
            if (lv_obj_check_type(lv_obj_get_child(c, k), &lv_button_class)) btn = lv_obj_get_child(c, k);
        break;
    }
    tap(btn);
    frames(300);
    EXPECT(s_picking);
    EXPECT(!lv_obj_has_flag(s_picker_cancel, LV_OBJ_FLAG_HIDDEN));
    tap(s_picker_cancel);
    frames(1500);
    EXPECT(!s_picking && D.valid);

    /* reload the saved file as on the next launch */
    s_n_saved = 0; saved_load();
    EXPECT(s_n_saved == 1 && s_saved[0].model == want);

    /* headset goes away and comes back: remembered, no picker */
    hs_device = 0; frames(500); hs_device = 1; hs_phase = HB_BT_IDLE; frames(3000);
    EXPECT(!s_picking && D.valid);

    /* a new, silent headset: picker; choosing a model then gets no answer -> change button */
    hs_bd[5] = 0x77; hs_silent = 1; frames(500);
    EXPECT(s_picking);
    tap(s_pick_btn[mi]);
    frames(20000);
    EXPECT(s_no_response);
    EXPECT(!lv_obj_has_flag(s_change_btn, LV_OBJ_FLAG_HIDDEN));
    shot("4_no_answer");
    s_n_saved = 0; saved_load();
    EXPECT(s_n_saved == 2);

    /* disconnected: the screen names the headset and offers to change it; the choice is saved for it */
    const scq_model_t *other = scq_models[scq_models[0] == want ? 1 : 0];
    unsigned oi = scq_models[0] == want ? 1 : 0;
    hs_device = 0; hs_silent = 0; frames(500);
    EXPECT(!s_picking);
    EXPECT(!lv_obj_has_flag(s_change_btn, LV_OBJ_FLAG_HIDDEN));
    EXPECT(strstr(lv_label_get_text(s_sub), want->name) != 0);
    shot("5_no_headphones");
    tap(s_change_btn);
    frames(300);
    EXPECT(s_picking);
    EXPECT(!lv_obj_has_flag(s_picker_cancel, LV_OBJ_FLAG_HIDDEN));
    tap(s_pick_btn[oi]);
    frames(500);
    EXPECT(!s_picking && s_model == other);
    EXPECT(saved_find(hs_bd) == other);
    EXPECT(strstr(lv_label_get_text(s_sub), other->name) != 0);

    /* nothing known yet (as on a first launch): the choice goes to the next new headphones */
    s_bd_known = 0;
    tap(s_change_btn); frames(300);
    tap(s_pick_btn[mi]); frames(500);
    EXPECT(s_pending == want);
    hs_bd[5] = 0x88; hs_device = 1; hs_phase = HB_BT_IDLE; frames(3000);
    EXPECT(!s_picking && D.valid && s_model == want);
    EXPECT(saved_find(hs_bd) == want);

    printf("%s: %s\n", code, fails ? "FAILED" : "ok");
    return fails ? 1 : 0;
}
