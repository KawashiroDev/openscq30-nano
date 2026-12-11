/*
 * scq_device.c — the model-independent part: state, settings, packets. See scq_device.h.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "scq_device.h"

static void copy(void *d, const void *s, unsigned n)
{
    uint8_t *dd = (uint8_t *)d;
    const uint8_t *ss = (const uint8_t *)s;
    for (unsigned i = 0; i < n; i++) dd[i] = ss[i];
}

static void zero(void *d, unsigned n)
{
    uint8_t *dd = (uint8_t *)d;
    for (unsigned i = 0; i < n; i++) dd[i] = 0;
}

static int same(const uint8_t *a, const uint8_t *b, unsigned n)
{
    for (unsigned i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}

static int streq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int checksum_of(const scq_dev_t *d) { return !(d->model->flags & MF_NO_CHECKSUM); }

/* ---- layout cursor -------------------------------------------------------------------------- */
void scq_cur_init(scq_cur_t *c, const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    c->b = b;
    c->n = n;
    c->pos = 0;
    c->ok = 1;
    c->lo = lo;
    for (unsigned i = 0; i < SL_COUNT; i++) { lo->off[i] = -1; lo->len[i] = 0; }
}

void scq_at(scq_cur_t *c, unsigned slot, unsigned len)
{
    if (c->pos + len > c->n) { c->ok = 0; c->pos = c->n; return; }
    c->lo->off[slot] = (int16_t)c->pos;
    c->lo->len[slot] = (uint8_t)len;
    c->pos += len;
}

void scq_skip(scq_cur_t *c, unsigned len)
{
    if (c->pos + len > c->n) { c->ok = 0; c->pos = c->n; return; }
    c->pos += len;
}

uint8_t scq_peek(const scq_cur_t *c, unsigned ahead)
{
    return c->pos + ahead < c->n ? c->b[c->pos + ahead] : 0;
}

int scq_left(const scq_cur_t *c) { return (int)c->n - (int)c->pos; }

/* ---- state ------------------------------------------------------------------------------------ */
void scq_dev_init(scq_dev_t *d, const scq_model_t *m)
{
    zero(d, sizeof *d);
    d->model = m;
    for (unsigned i = 0; i < SL_COUNT; i++) d->lo.off[i] = -1;
}

const uint8_t *scq_slot(const scq_dev_t *d, const uint8_t *st, unsigned slot)
{
    if (d->lo.off[slot] < 0) return 0;
    return st + d->lo.off[slot];
}

static uint8_t *slot_w(const scq_dev_t *d, uint8_t *st, unsigned slot)
{
    if (d->lo.off[slot] < 0) return 0;
    return st + d->lo.off[slot];
}

/* Write len bytes of an update into a slot, from byte `at` of it. */
static int update(scq_dev_t *d, unsigned slot, unsigned at, const uint8_t *b, unsigned n)
{
    uint8_t *p = slot_w(d, d->st, slot);
    if (!p || !d->valid || at + n > d->lo.len[slot]) return 0;
    if (same(p + at, b, n)) return 0;
    copy(p + at, b, n);
    return 1;
}

int scq_dev_apply(scq_dev_t *d, const scq_packet_t *pkt)
{
    const scq_model_t *m = d->model;
    const uint8_t *b = pkt->body;
    unsigned n = pkt->body_len;
    switch (((unsigned)pkt->cmd0 << 8) | pkt->cmd1) {
    case 0x0101: {
        scq_layout_t lo;
        if (n > SCQ_RX_MAX_BODY || !m->layout(b, n, &lo)) return 0;
        copy(d->st, b, n);
        d->len = (uint16_t)n;
        d->lo = lo;
        d->valid = 1;
        return 1;
    }
    case 0x0601:                                   /* sound modes */
        if (n < m->sound_modes_len) return 0;
        return update(d, SL_SOUND_MODES, 0, b, m->sound_modes_len);
    case 0x0102:                                   /* tws status */
        return n >= 2 ? update(d, SL_TWS, 0, b, 2) : 0;
    case 0x0103:                                   /* battery level */
        if (d->lo.off[SL_BATT_DUAL] >= 0) return n >= 2 ? update(d, SL_BATT_DUAL, 0, b, 2) : 0;
        if (d->lo.off[SL_BATT_LEVELS] >= 0) return n >= 2 ? update(d, SL_BATT_LEVELS, 0, b, 2) : 0;
        return n == 1 ? update(d, SL_BATT, 0, b, 1) : 0;
    case 0x0104:                                   /* battery charging */
        if (d->lo.off[SL_BATT_DUAL] >= 0) return n == 2 ? update(d, SL_BATT_DUAL, 2, b, 2) : 0;
        return n == 1 && d->lo.len[SL_BATT] >= 2 ? update(d, SL_BATT, 1, b, 1) : 0;
    case 0x0105:                                   /* serial number and firmware version */
        if (!(m->flags & MF_ASK_SERIAL) || n != 26) return 0;
        return update(d, SL_FW_DUAL, 0, b, 10) | update(d, SL_SERIAL, 0, b + 10, 16);
    case 0x017f:                                   /* LDAC state */
        return n == 1 ? update(d, SL_LDAC, 0, b, 1) : 0;
    case 0x0110:                                   /* voice prompt */
        return n == 1 ? update(d, SL_VOICE_PROMPT, 0, b, 1) : 0;
    case 0x0111:                                   /* gaming mode */
        return n == 1 ? update(d, SL_GAMING_MODE, 0, b, 1) : 0;
    default:
        return 0;
    }
}

unsigned scq_dev_requests(const scq_dev_t *d, uint8_t *out, unsigned cap)
{
    int ck = checksum_of(d);
    unsigned n = scq_encode(out, cap, 0x01, 0x01, 0, 0, ck);
    if (d->model->flags & MF_ASK_SERIAL) n += scq_encode(out + n, cap - n, 0x01, 0x05, 0, 0, ck);
    if (d->model->flags & MF_ASK_LDAC) n += scq_encode(out + n, cap - n, 0x01, 0x7f, 0, 0, ck);
    if (d->model->flags & MF_ASK_VOICE) n += scq_encode(out + n, cap - n, 0x01, 0x10, 0, 0, ck);
    return n;
}

unsigned scq_packet_len(const uint8_t *p, unsigned avail)
{
    if (avail < SCQ_HDR_LEN) return 0;
    unsigned total = (unsigned)p[7] | ((unsigned)p[8] << 8);
    return total <= avail && total >= SCQ_HDR_LEN ? total : 0;
}

unsigned scq_emit(uint8_t *out, unsigned cap, const scq_dev_t *d, uint8_t c0, uint8_t c1,
                  const uint8_t *body, unsigned n)
{
    return scq_encode(out, cap, c0, c1, body, n, checksum_of(d));
}

/* ---- settings --------------------------------------------------------------------------------- */
static int index_of(const scq_dev_t *d, const scq_setting_t *s)
{
    return (int)(s - d->model->settings);
}

const scq_setting_t *scq_dev_setting(const scq_dev_t *d, const char *id)
{
    for (unsigned i = 0; i < d->model->n_settings; i++)
        if (streq(d->model->settings[i].id, id)) return &d->model->settings[i];
    return 0;
}

int scq_dev_has(const scq_dev_t *d, const scq_setting_t *s)
{
    if (!d->valid || d->lo.off[s->slot] < 0) return 0;
    if (s->kind == SK_EQ_PRESET || s->kind == SK_EQ_BANDS) return d->model->eq != 0;
    return s->byte < d->lo.len[s->slot];
}

static unsigned mask_of(const scq_setting_t *s) { return s->bits >= 8 ? 0xffu : (1u << s->bits) - 1u; }

static int raw_in(const scq_dev_t *d, const uint8_t *st, const scq_setting_t *s)
{
    const uint8_t *p = scq_slot(d, st, s->slot);
    if (!p || s->byte >= d->lo.len[s->slot]) return -1;
    return (int)((p[s->byte] >> s->shift) & mask_of(s));
}

static void raw_out(const scq_dev_t *d, uint8_t *st, const scq_setting_t *s, unsigned v)
{
    uint8_t *p = slot_w(d, st, s->slot);
    if (!p || s->byte >= d->lo.len[s->slot]) return;
    unsigned m = mask_of(s) << s->shift;
    p[s->byte] = (uint8_t)((p[s->byte] & ~m) | ((v << s->shift) & m));
}

int scq_dev_raw(const scq_dev_t *d, const scq_setting_t *s) { return raw_in(d, d->st, s); }

int scq_dev_visible(const scq_dev_t *d, const scq_setting_t *s)
{
    if (!scq_dev_has(d, s)) return 0;
    if ((s->kind == SK_EQ_PRESET || s->kind == SK_EQ_BANDS) && !scq_dev_eq_available(d)) return 0;
    for (unsigned i = 0; i < 2; i++) {
        if (!s->cond[i].setting) continue;
        const scq_setting_t *o = &d->model->settings[s->cond[i].setting - 1];
        int v = raw_in(d, d->st, o);
        if (o->kind == SK_TOGGLE || o->kind == SK_SELECT) {
            if (v < 0 || v > 15 || !(s->cond[i].values & (1u << v))) return 0;
        }
    }
    return 1;
}

int scq_dev_eq_available(const scq_dev_t *d)
{
    const scq_eq_t *eq = d->model->eq;
    if (!eq || !d->valid || d->lo.off[SL_EQ] < 0) return 0;
    if (eq->needs_tws) {
        const uint8_t *t = scq_slot(d, d->st, SL_TWS);
        if (t && !t[1]) return 0;
    }
    return 1;
}

static int range_from_raw(const scq_setting_t *s, int raw)
{
    int v = raw;
    if (s->enc == ENC_6_MINUS) v = 6 - raw;
    else if (s->enc == ENC_MINUS_6) v = raw - 6;
    if (v < s->min) v = s->min;
    if (v > s->max) v = s->max;
    return v;
}

static unsigned range_to_raw(const scq_setting_t *s, int v)
{
    if (v < s->min) v = s->min;
    if (v > s->max) v = s->max;
    if (s->enc == ENC_6_MINUS) return (unsigned)(6 - v);
    if (s->enc == ENC_MINUS_6) return (unsigned)(v + 6);
    return (unsigned)v;
}

/* ---- equalizer -------------------------------------------------------------------------------- */
static uint16_t eq_preset_id(const scq_dev_t *d, const uint8_t *st)
{
    const uint8_t *p = scq_slot(d, st, SL_EQ);
    if (d->model->eq->preset_id_bytes == 1) return p[0];
    return (uint16_t)(p[0] | (p[1] << 8));
}

static const uint8_t *eq_values(const scq_dev_t *d, const uint8_t *st)
{
    return scq_slot(d, st, SL_EQ) + d->model->eq->preset_id_bytes;
}

static int eq_from_byte(const scq_eq_t *eq, uint8_t b)
{
    int v = (int)b + eq->min;
    if (v > eq->max) v = eq->max;
    return v;
}

static uint8_t eq_to_byte(const scq_eq_t *eq, int v)
{
    if (v < eq->min) v = eq->min;
    if (v > eq->max) v = eq->max;
    return (uint8_t)(v - eq->min);
}

/* volume_adjustments_channel_1: the first channel present. */
static const uint8_t *eq_channel1(const scq_dev_t *d, const uint8_t *st)
{
    const scq_eq_t *eq = d->model->eq;
    const uint8_t *v = eq_values(d, st);
    for (unsigned c = 0; c < eq->channels; c++)
        if (v[c * eq->bands] != 0xff) return v + c * eq->bands;
    return 0;
}

unsigned scq_dev_get_eq(const scq_dev_t *d, int16_t *bands)
{
    const scq_eq_t *eq = d->model->eq;
    if (!eq || d->lo.off[SL_EQ] < 0) return 0;
    const uint8_t *c1 = eq_channel1(d, d->st);
    for (unsigned i = 0; i < eq->visible; i++) bands[i] = (int16_t)(c1 ? eq_from_byte(eq, c1[i]) : 0);
    return eq->visible;
}

/* EqualizerConfiguration::new_all_bands_present(id, values_to_volume_adjustments(values, Fixed([0, 0]))) */
static void eq_write(const scq_dev_t *d, uint8_t *st, uint16_t id, const int16_t *values, unsigned n)
{
    const scq_eq_t *eq = d->model->eq;
    uint8_t *p = slot_w(d, st, SL_EQ);
    p[0] = (uint8_t)(id & 0xff);
    if (eq->preset_id_bytes == 2) p[1] = (uint8_t)(id >> 8);
    uint8_t *v = p + eq->preset_id_bytes;
    for (unsigned c = 0; c < eq->channels; c++)
        for (unsigned i = 0; i < eq->bands; i++)
            v[c * eq->bands + i] = eq_to_byte(eq, i < n ? values[i] : 0);
}

static int eq_preset_index(const scq_dev_t *d, const uint8_t *st)
{
    const scq_eq_t *eq = d->model->eq;
    uint16_t id = eq_preset_id(d, st);
    for (unsigned i = 0; i < *eq->n_presets; i++)
        if (eq->presets[i].id == id) return (int)i;
    return -1;
}

/* The equalizer bytes as the set packets send them: each channel's bands (ff.. when absent),
 * plain or through the DRC. */
unsigned scq_put_eq_bands(const scq_dev_t *d, const uint8_t *st, uint8_t *o, int drc)
{
    const scq_eq_t *eq = d->model->eq;
    const uint8_t *v = eq_values(d, st);
    unsigned n = 0;
    for (unsigned c = 0; c < eq->channels; c++) {
        const uint8_t *ch = v + c * eq->bands;
        if (ch[0] == 0xff) {
            for (unsigned i = 0; i < eq->bands; i++) o[n++] = 0xff;
            continue;
        }
        if (!drc) {
            for (unsigned i = 0; i < eq->bands; i++) o[n++] = eq_to_byte(eq, eq_from_byte(eq, ch[i]));
            continue;
        }
        int16_t in[10], out[10];
        for (unsigned i = 0; i < eq->bands && i < 10; i++) in[i] = (int16_t)eq_from_byte(eq, ch[i]);
        for (unsigned i = eq->bands; i < 8; i++) in[i] = 0;
        scq_eq_apply_drc(in, out, eq->bands, eq->min, eq->max);
        for (unsigned i = 0; i < eq->bands; i++) o[n++] = eq_to_byte(eq, out[i]);
    }
    return n;
}

/* ---- get ---------------------------------------------------------------------------------------- */
static int get_in(const scq_dev_t *d, const uint8_t *st, const scq_setting_t *s)
{
    int raw;
    switch (s->kind) {
    case SK_SELECT:
        raw = raw_in(d, st, s);
        for (unsigned i = 0; i < s->n_opts; i++) if (s->opts[i].value == raw) return (int)i;
        return -1;
    case SK_TOGGLE:
        return (raw_in(d, st, s) > 0) != (s->enc == ENC_INVERT);
    case SK_RANGE:
        raw = raw_in(d, st, s);
        return raw < 0 ? s->min : range_from_raw(s, raw);
    case SK_APO: {
        const uint8_t *p = scq_slot(d, st, s->slot);
        if (!p) return 0;
        return p[0] && p[1] < s->n_opts ? p[1] + 1 : 0;
    }
    case SK_EQ_PRESET:
        return d->model->eq ? eq_preset_index(d, st) : -1;
    default:
        return raw_in(d, st, s);
    }
}

int scq_dev_get(const scq_dev_t *d, const scq_setting_t *s) { return get_in(d, d->st, s); }

static void put_dec(char *out, unsigned cap, unsigned *n, int v)
{
    char tmp[12];
    unsigned k = 0;
    unsigned u = v < 0 ? (unsigned)-v : (unsigned)v;
    if (v < 0 && *n + 1 < cap) out[(*n)++] = '-';
    do { tmp[k++] = (char)('0' + u % 10u); u /= 10u; } while (u && k < sizeof tmp);
    while (k && *n + 1 < cap) out[(*n)++] = tmp[--k];
}

static void put_str(char *out, unsigned cap, unsigned *n, const char *s)
{
    while (s && *s && *n + 1 < cap) out[(*n)++] = *s++;
}

void scq_dev_text(const scq_dev_t *d, const scq_setting_t *s, char *out, unsigned cap)
{
    unsigned n = 0;
    int v;
    if (!cap) return;
    switch (s->kind) {
    case SK_SELECT:
        v = scq_dev_get(d, s);
        put_str(out, cap, &n, v >= 0 ? s->opts[v].key : "?");
        break;
    case SK_TOGGLE:
        put_str(out, cap, &n, scq_dev_get(d, s) ? "true" : "false");
        break;
    case SK_RANGE:
        put_dec(out, cap, &n, scq_dev_get(d, s));
        break;
    case SK_APO:
        v = scq_dev_get(d, s);
        put_str(out, cap, &n, v ? s->opts[v - 1].key : "disabled");
        break;
    case SK_EQ_PRESET:
        v = scq_dev_get(d, s);
        if (v >= 0) put_str(out, cap, &n, d->model->eq->presets[v].name);
        break;
    case SK_EQ_BANDS: {
        int16_t b[10];
        unsigned k = scq_dev_get_eq(d, b);
        for (unsigned i = 0; i < k; i++) {
            if (i) put_str(out, cap, &n, ",");
            put_dec(out, cap, &n, b[i]);
        }
        break;
    }
    case SK_INFO: {
        const uint8_t *p = scq_slot(d, d->st, s->slot);
        if (!p) break;
        p += s->byte;
        int raw = raw_in(d, d->st, s);
        switch (s->info) {
        case INFO_TEXT:
            for (unsigned i = 0; i < s->len && n + 1 < cap; i++)
                out[n++] = (p[i] >= 0x20 && p[i] < 0x7f) ? (char)p[i] : '?';
            break;
        case INFO_LEVEL:
            put_dec(out, cap, &n, raw + s->max);
            put_str(out, cap, &n, "/");
            put_dec(out, cap, &n, s->min);
            break;
        case INFO_YESNO: put_str(out, cap, &n, raw == 1 ? "Yes" : "No"); break;
        case INFO_HOST: put_str(out, cap, &n, raw ? "Right" : "Left"); break;
        case INFO_BOOL: put_str(out, cap, &n, raw ? "true" : "false"); break;
        case INFO_RATIO5: put_dec(out, cap, &n, raw); put_str(out, cap, &n, "/5"); break;
        case INFO_TWS: put_str(out, cap, &n, raw ? "Connected" : "Disconnected"); break;
        case INFO_FW:
            if (p[0] >= '0' && p[0] <= '9')
                for (unsigned i = 0; i < 5 && n + 1 < cap; i++) out[n++] = (char)p[i];
            break;
        case INFO_OPTION:
            for (unsigned i = 0; i < s->n_opts; i++)
                if (s->opts[i].value == raw) put_str(out, cap, &n, s->opts[i].key);
            break;
        }
        break;
    }
    }
    out[n] = 0;
}

/* ---- set ---------------------------------------------------------------------------------------- */
static void change_in(const scq_dev_t *d, uint8_t *st, const scq_change_t *c)
{
    const scq_setting_t *s = c->s;
    const scq_eq_t *eq = d->model->eq;
    if (!scq_dev_has(d, s)) return;
    switch (s->kind) {
    case SK_SELECT:
        if (c->value >= 0 && c->value < s->n_opts) raw_out(d, st, s, s->opts[c->value].value);
        break;
    case SK_TOGGLE:
        raw_out(d, st, s, (c->value != 0) != (s->enc == ENC_INVERT) ? 1u : 0u);
        break;
    case SK_RANGE:
        raw_out(d, st, s, range_to_raw(s, c->value));
        break;
    case SK_APO: {
        uint8_t *p = slot_w(d, st, s->slot);
        if (c->value > 0 && c->value <= s->n_opts) { p[0] = 1; p[1] = (uint8_t)(c->value - 1); }
        else p[0] = 0;
        break;
    }
    case SK_EQ_PRESET: {
        if (!eq || !scq_dev_eq_available(d)) break;
        if (c->value >= 0 && (unsigned)c->value < *eq->n_presets) {
            const scq_preset_t *pr = &eq->presets[c->value];
            eq_write(d, st, pr->id, pr->bands, pr->n);
        } else if (eq->custom_id != 0xffff) {
            const uint8_t *c1 = eq_channel1(d, st);
            int16_t v[10];
            if (!c1) break;
            for (unsigned i = 0; i < eq->visible; i++) v[i] = (int16_t)eq_from_byte(eq, c1[i]);
            eq_write(d, st, eq->custom_id, v, eq->visible);
        }
        break;
    }
    case SK_EQ_BANDS:
        if (!eq || !scq_dev_eq_available(d) || eq->custom_id == 0xffff || !c->bands) break;
        eq_write(d, st, eq->custom_id, c->bands, eq->visible);
        break;
    default:
        break;
    }
}

static uint8_t s_work[SCQ_STATE_MAX];

unsigned scq_dev_set(const scq_dev_t *d, const scq_change_t *ch, unsigned n, uint8_t *out, unsigned cap)
{
    const scq_model_t *m = d->model;
    unsigned w = 0;
    if (!d->valid) return 0;
    copy(s_work, d->st, sizeof s_work);
    for (unsigned i = 0; i < n; i++) change_in(d, s_work, &ch[i]);
    for (unsigned g = 0; g < m->n_groups; g++) {
        const scq_group_t *gr = &m->groups[g];
        const uint8_t *cur = scq_slot(d, d->st, gr->slot);
        const uint8_t *want = scq_slot(d, s_work, gr->slot);
        unsigned len = gr->len ? gr->len : d->lo.len[gr->slot];
        if (!cur || len > d->lo.len[gr->slot] || same(cur, want, len)) continue;
        if (gr->build) w += gr->build(d, d->st, s_work, out + w, cap - w);
        else w += scq_emit(out + w, cap - w, d, gr->c0, gr->c1, want, len);
    }
    return w;
}

void scq_dev_commit(scq_dev_t *d, const scq_change_t *ch, unsigned n)
{
    for (unsigned i = 0; i < n; i++) change_in(d, d->st, &ch[i]);
}

/* ---- sound modes in steps ------------------------------------------------------------------------ */
#define MIG_MAX_STATES 96
#define MIG_MAX_FIELDS 8

typedef struct { uint8_t v[MIG_MAX_FIELDS]; int8_t prev; } mig_node_t;

static unsigned mig_get(const scq_mfield_t *f, const uint8_t *b)
{
    unsigned m = f->bits >= 8 ? 0xffu : (1u << f->bits) - 1u;
    return (b[f->byte] >> f->shift) & m;
}

static void mig_put(const scq_mfield_t *f, uint8_t *b, unsigned v)
{
    unsigned m = (f->bits >= 8 ? 0xffu : (1u << f->bits) - 1u) << f->shift;
    b[f->byte] = (uint8_t)((b[f->byte] & ~m) | ((v << f->shift) & m));
}

static int mig_allowed(const scq_mfield_t *f, unsigned parent_value)
{
    return parent_value < 16 && (f->parent_values & (1u << parent_value));
}

/* The planner's interesting_reachable_nodes: (field, value) moves worth making from cur toward to,
 * in its order (each root, then depth first through the fields that depend on it). */
typedef struct { const scq_migration_t *m; const uint8_t *cur, *to; uint8_t (*mv)[2]; unsigned n, cap; } mig_ctx_t;

static void mig_push(mig_ctx_t *x, unsigned i, unsigned v)
{
    if (x->n < x->cap) { x->mv[x->n][0] = (uint8_t)i; x->mv[x->n][1] = (uint8_t)v; x->n++; }
}

static void mig_inner(mig_ctx_t *x, unsigned p)
{
    const scq_migration_t *m = x->m;
    for (unsigned c = p + 1; c < m->n; c++) {
        const scq_mfield_t *ch = &m->f[c];
        if (ch->parent != (int8_t)p) continue;
        if (mig_allowed(ch, x->cur[p])) {
            if (x->cur[c] != x->to[c]) mig_push(x, c, x->to[c]);
            mig_inner(x, c);
        } else {
            for (unsigned v = 0; v < 16; v++) {
                if (!(ch->parent_values & (1u << v))) continue;
                int dup = 0;
                for (unsigned k = 0; k < x->n; k++) if (x->mv[k][0] == p && x->mv[k][1] == v) dup = 1;
                if (!dup) mig_push(x, p, v);
            }
        }
    }
}

static unsigned mig_moves(const scq_migration_t *m, const uint8_t *cur, const uint8_t *to,
                          uint8_t (*mv)[2], unsigned cap)
{
    mig_ctx_t x = { m, cur, to, mv, 0, cap };
    for (unsigned i = 0; i < m->n; i++) {
        if (m->f[i].parent >= 0) continue;
        if (cur[i] != to[i]) mig_push(&x, i, to[i]);
        mig_inner(&x, i);
    }
    return x.n;
}

static int mig_same(const uint8_t *a, const uint8_t *b, unsigned n) { return same(a, b, n); }

unsigned scq_sound_modes_steps(const scq_dev_t *d, const uint8_t *cur, const uint8_t *want,
                               uint8_t *out, unsigned cap)
{
    const scq_migration_t *m = d->model->migration;
    const uint8_t *c = scq_slot(d, cur, SL_SOUND_MODES), *t = scq_slot(d, want, SL_SOUND_MODES);
    unsigned len = d->model->sound_modes_len;
    static mig_node_t q[MIG_MAX_STATES];
    uint8_t to[MIG_MAX_FIELDS] = { 0 };
    unsigned head = 0, tail = 0, w = 0;
    int found = -1;
    uint8_t body[16];

    if (!m) {
        copy(body, t, len);
        return scq_emit(out, cap, d, 0x06, 0x81, body, len);
    }
    zero(&q[0], sizeof q[0]);
    for (unsigned i = 0; i < m->n; i++) { q[0].v[i] = (uint8_t)mig_get(&m->f[i], c); to[i] = (uint8_t)mig_get(&m->f[i], t); }
    q[0].prev = -1;
    tail = 1;
    while (head < tail && found < 0) {
        uint8_t mv[24][2];
        unsigned k = mig_moves(m, q[head].v, to, mv, 24);
        for (unsigned i = 0; i < k && found < 0; i++) {
            mig_node_t nx = q[head];
            nx.v[mv[i][0]] = mv[i][1];
            nx.prev = (int8_t)head;
            int seen = 0;
            for (unsigned s = 0; s < tail; s++) if (mig_same(q[s].v, nx.v, m->n)) { seen = 1; break; }
            if (seen || tail >= MIG_MAX_STATES) continue;
            q[tail] = nx;
            if (mig_same(nx.v, to, m->n)) found = (int)tail;
            tail++;
        }
        head++;
    }
    if (found < 0) {                       /* no path (bytes outside the fields differ): send the target */
        copy(body, t, len);
        if (m->fix) m->fix(body);
        return scq_emit(out, cap, d, 0x06, 0x81, body, len);
    }
    /* walk back to collect the path, then send it in order */
    int path[MIG_MAX_STATES];
    unsigned np = 0;
    for (int i = found; i > 0; i = q[i].prev) path[np++] = i;
    while (np--) {
        copy(body, c, len);
        for (unsigned i = 0; i < m->n; i++) mig_put(&m->f[i], body, q[path[np]].v[i]);
        if (np == 0) {
            /* the last step is the target: bytes outside the fields come from it too */
            copy(body, t, len);
        }
        if (m->fix) m->fix(body);
        w += scq_emit(out + w, cap - w, d, 0x06, 0x81, body, len);
    }
    return w;
}

/* For the models table: the setting's index, to name it in another setting's condition. */
int scq_setting_index(const scq_dev_t *d, const scq_setting_t *s) { return index_of(d, s); }
