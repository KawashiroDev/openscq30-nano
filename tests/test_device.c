/*
 * Host test of proto/scq_device.c and proto/scq_models.c against OpenSCQ30's own device tests
 * (tests/openscq30_cases.c, made by tools/extract_tests.py): each case feeds the state packets a test
 * feeds OpenSCQ30, then checks the settings it checks and the packets it expects for each change.
 *
 * Settings this port does not have (buttons, HearID, lights...) are counted, not failed.
 * Usage: test_device [-v] [model]
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "scq_device.h"
#include "test_cases.h"

static int verbose;
static unsigned n_checked, n_failed, n_unsupported, n_sets_ok, n_sets_failed, n_sets_skipped;
static const char *only;

static void hex(const char *tag, const uint8_t *p, unsigned n)
{
    printf("      %s (%u):", tag, n);
    for (unsigned i = 0; i < n; i++) printf(" %02x", p[i]);
    printf("\n");
}

static int option_index(const scq_setting_t *s, const char *key)
{
    for (unsigned i = 0; i < s->n_opts; i++)
        if (!strcmp(s->opts[i].key, key)) return (int)i;
    return -1;
}

static int preset_index(const scq_dev_t *d, const char *name)
{
    const scq_eq_t *eq = d->model->eq;
    for (unsigned i = 0; eq && i < *eq->n_presets; i++)
        if (!strcmp(eq->presets[i].name, name)) return (int)i;
    return -2;
}

/* Compare one expected value. 1 ok, 0 mismatch, -1 not comparable here. */
static int check_value(const scq_dev_t *d, const scq_setting_t *s, const tc_value_t *v, char *got, unsigned cap)
{
    scq_dev_text(d, s, got, cap);
    switch (v->kind) {
    case TV_STR:
        return !strcmp(got, v->s);
    case TV_NONE:
        if (s->kind == SK_EQ_PRESET) return scq_dev_get(d, s) < 0;
        return got[0] == 0;
    case TV_BOOL:
        return scq_dev_get(d, s) == (v->i != 0) || !strcmp(got, v->i ? "true" : "false");
    case TV_INT:
        snprintf(got, cap, "%d", scq_dev_get(d, s));
        return scq_dev_get(d, s) == v->i;
    case TV_VEC: {
        int16_t b[10];
        unsigned k = scq_dev_get_eq(d, b);
        if ((int)k != v->n) return 0;
        for (unsigned i = 0; i < k; i++) if (b[i] != v->v[i]) return 0;
        return 1;
    }
    }
    return -1;
}

/* Turn an expected setting into a change. 0 if this port cannot express it. */
static int to_change(const scq_dev_t *d, const tc_setting_t *t, scq_change_t *ch, int16_t *bands)
{
    const scq_setting_t *s = scq_dev_setting(d, t->id);
    const tc_value_t *v = &t->value;
    if (!s) return 0;
    ch->s = s;
    ch->bands = 0;
    switch (s->kind) {
    case SK_SELECT:
        if (v->kind != TV_STR) return 0;
        ch->value = option_index(s, v->s);
        return ch->value >= 0;
    case SK_APO:
        if (v->kind != TV_STR) return 0;
        if (!strcmp(v->s, "disabled")) { ch->value = 0; return 1; }
        ch->value = option_index(s, v->s) + 1;
        return ch->value > 0;
    case SK_TOGGLE:
        ch->value = v->i != 0;
        return v->kind == TV_BOOL;
    case SK_RANGE:
        ch->value = v->i;
        return v->kind == TV_INT;
    case SK_EQ_PRESET:
        if (v->kind == TV_NONE) { ch->value = -1; return 1; }
        if (v->kind != TV_STR) return 0;
        ch->value = preset_index(d, v->s);
        return ch->value >= 0;
    case SK_EQ_BANDS:
        if (v->kind != TV_VEC) return 0;
        for (int i = 0; i < v->n && i < 10; i++) bands[i] = v->v[i];
        ch->bands = bands;
        return 1;
    default:
        return 0;
    }
}

/* Check expected values; returns 1 if any differs. */
static int check_values(const scq_dev_t *d, const tc_case_t *c, const tc_setting_t *values, unsigned n)
{
    char got[128];
    int failed = 0;
    for (unsigned i = 0; i < n; i++) {
        const tc_setting_t *t = &values[i];
        const scq_setting_t *s = scq_dev_setting(d, t->id);
        if (!s || !scq_dev_has(d, s)) {
            n_unsupported++;
            if (verbose) printf("  -    %s %s: %s not ported\n", c->model, c->name, t->id);
            continue;
        }
        int r = check_value(d, s, &t->value, got, sizeof got);
        n_checked++;
        if (r == 0) {
            n_failed++;
            failed = 1;
            printf("FAIL %s %s: %s = \"%s\", expected ", c->model, c->name, t->id, got);
            switch (t->value.kind) {
            case TV_STR: printf("\"%s\"\n", t->value.s); break;
            case TV_NONE: printf("none\n"); break;
            case TV_BOOL: printf("%s\n", t->value.i ? "true" : "false"); break;
            case TV_INT: printf("%d\n", t->value.i); break;
            default:
                printf("[");
                for (int k = 0; k < t->value.n; k++) printf("%s%d", k ? "," : "", t->value.v[k]);
                printf("]\n");
            }
        }
    }
    return failed;
}

static void run_case(const tc_case_t *c)
{
    const scq_model_t *m = scq_model_by_code(c->model);
    static scq_dev_t d;
    int case_failed = 0;

    if (!m) { printf("SKIP %s %s: model not ported\n", c->model, c->name); return; }
    scq_dev_init(&d, m);
    for (unsigned i = 0; i < c->n_resp; i++) {
        scq_packet_t p;
        p.cmd0 = c->resp[i].c0;
        p.cmd1 = c->resp[i].c1;
        p.body = c->resp[i].data;
        p.body_len = c->resp[i].len;
        scq_dev_apply(&d, &p);
    }
    if (!d.valid) {
        printf("FAIL %s %s: state packet not parsed\n", c->model, c->name);
        n_failed++;
        return;
    }
    if (check_values(&d, c, c->values, c->n_values)) case_failed = 1;
    for (unsigned k = 0; k < c->n_sets; k++) {
        const tc_set_t *set = &c->sets[k];
        scq_change_t ch[16];
        int16_t bands[16][10];
        int ok = 1;
        for (unsigned i = 0; i < set->n_settings && ok; i++)
            ok = to_change(&d, &set->settings[i], &ch[i], bands[i]);
        if (!ok) {
            n_sets_skipped++;
            if (verbose) printf("  -    %s %s: set %u uses settings not ported\n", c->model, c->name, k);
            return;      /* later sets build on this one */
        }
        static uint8_t got_p[4096], want_p[4096];
        unsigned gn = scq_dev_set(&d, ch, set->n_settings, got_p, sizeof got_p);
        unsigned wn = 0;
        for (unsigned p = 0; p < set->n_packets; p++)
            wn += scq_encode(want_p + wn, sizeof want_p - wn, set->packets[p].c0, set->packets[p].c1,
                             set->packets[p].data, set->packets[p].len, !(m->flags & MF_NO_CHECKSUM));
        if (gn != wn || memcmp(got_p, want_p, wn)) {
            n_sets_failed++;
            case_failed = 1;
            printf("FAIL %s %s: set %u (%s", c->model, c->name, k, set->settings[0].id);
            for (unsigned i = 1; i < set->n_settings; i++) printf(", %s", set->settings[i].id);
            printf(")\n");
            hex("got ", got_p, gn);
            hex("want", want_p, wn);
        } else {
            n_sets_ok++;
        }
        scq_dev_commit(&d, ch, set->n_settings);
        if (check_values(&d, c, set->after, set->n_after)) case_failed = 1;
    }
    if (verbose && !case_failed) printf("ok   %s %s\n", c->model, c->name);
}

/* ---- checks of the engine itself ------------------------------------------------------------- */
static void check_models(void)
{
    for (unsigned i = 0; i < scq_model_count; i++) {
        const scq_model_t *m = scq_models[i];
        if (scq_model_by_code(m->code) != m) { printf("FAIL model %s: lookup\n", m->code); n_failed++; }
        for (unsigned k = 0; k < m->n_settings; k++) {
            const scq_setting_t *s = &m->settings[k];
            for (unsigned c = 0; c < 2; c++)
                if (s->cond[c].setting > m->n_settings) {
                    printf("FAIL model %s: %s condition names setting %u\n", m->code, s->id, s->cond[c].setting);
                    n_failed++;
                }
            if ((s->kind == SK_EQ_PRESET || s->kind == SK_EQ_BANDS) && !m->eq) {
                printf("FAIL model %s: %s without an equalizer\n", m->code, s->id);
                n_failed++;
            }
        }
        if (m->migration && m->migration->n > 8) { printf("FAIL model %s: migration\n", m->code); n_failed++; }
    }
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) verbose = 1;
        else only = argv[i];
    }
    check_models();
    for (unsigned i = 0; i < tc_case_count; i++)
        if (!only || !strcmp(only, tc_cases[i].model)) run_case(&tc_cases[i]);
    printf("test_device: %u values checked, %u not ported; sets: %u ok, %u not ported; %u failures\n",
           n_checked, n_unsupported, n_sets_ok, n_sets_skipped, n_failed + n_sets_failed);
    return n_failed + n_sets_failed ? 1 : 0;
}
