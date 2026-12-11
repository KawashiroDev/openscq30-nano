/*
 * scq_models.c — the Soundcore models OpenSCQ30 supports: where each keeps its settings in its state
 * packet, which settings it has, and how they are sent. Ported from OpenSCQ30's
 * lib/src/devices/soundcore/<model>.rs and <model>/ (GPL-3.0-or-later); the comments name the
 * structures each byte comes from.
 *
 * Not ported: button configuration, HearID, and features specific to one model that are not settings
 * of the common kinds (lights, alarms, spatial audio, case language...).
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "scq_device.h"

#define N(a) ((uint8_t)(sizeof(a) / sizeof((a)[0])))

/* ---- option tables (OpenSCQ30 enum variant names) ------------------------------------------- */
static const scq_opt_t O_AMBIENT[] = {               /* AmbientSoundMode */
    { "NoiseCanceling", "ANC", 0 }, { "Normal", "Normal", 2 }, { "Transparency", "Transp.", 1 },
};
static const scq_opt_t O_AMBIENT_NT[] = {
    { "Normal", "Normal", 2 }, { "Transparency", "Transparency", 1 },
};
static const scq_opt_t O_TRANSPARENCY[] = {           /* TransparencyMode */
    { "FullyTransparent", "Full", 0 }, { "VocalMode", "Vocal", 1 },
};
static const scq_opt_t O_NC_SCENE[] = {               /* NoiseCancelingMode (v1 / multi-scene) */
    { "Transport", "Transport", 0 }, { "Outdoor", "Outdoor", 1 }, { "Indoor", "Indoor", 2 },
};
static const scq_opt_t O_NC_SCENE_CUSTOM[] = {
    { "Transport", "Transport", 0 }, { "Outdoor", "Outdoor", 1 }, { "Indoor", "Indoor", 2 },
    { "Custom", "Custom", 3 },
};
static const scq_opt_t O_REFRESH[] = {                /* DecibelReadingRefreshRate */
    { "RealTime", "Real time", 0 }, { "10s", "10 s", 1 }, { "1m", "1 min", 2 },
};
static const scq_opt_t O_APO_HALF_HOUR[] = {          /* AutoPowerOffDuration::half_hour_increments */
    { "30m", "30 min", 0 }, { "60m", "60 min", 1 }, { "90m", "90 min", 2 }, { "120m", "120 min", 3 },
};
static const scq_opt_t O_APO_10_60[] = {              /* ten_twenty_thirty_sixty */
    { "10m", "10 min", 0 }, { "20m", "20 min", 1 }, { "30m", "30 min", 2 }, { "60m", "60 min", 3 },
};
static const scq_opt_t O_APO_30_300[] = {             /* thirty_sixty_one_eighty_three_hundred */
    { "30m", "30 min", 0 }, { "60m", "60 min", 1 }, { "180m", "180 min", 2 }, { "300m", "300 min", 3 },
};
static const scq_opt_t O_APO_ALL[] = {                /* AutoPowerOffDuration::VARIANTS */
    { "10m", "10 min", 0 }, { "20m", "20 min", 1 }, { "30m", "30 min", 2 }, { "60m", "60 min", 3 },
    { "90m", "90 min", 4 }, { "120m", "120 min", 5 }, { "180m", "180 min", 6 }, { "300m", "300 min", 7 },
};

/* ---- setting macros ----------------------------------------------------------------------- */
#define IF(idx, mask)   { (uint8_t)((idx) + 1), 0, (uint16_t)(mask) }
#define B(v)            (1u << (v))

#define SEL(id_, lab_, cat_, slot_, byte_, opts_, ...) \
    { .id = id_, .label = lab_, .kind = SK_SELECT, .cat = cat_, .slot = slot_, .byte = byte_, \
      .bits = 8, .opts = opts_, .n_opts = N(opts_), .cond = { __VA_ARGS__ } }
#define SELB(id_, lab_, cat_, slot_, byte_, sh_, bits_, opts_, ...) \
    { .id = id_, .label = lab_, .kind = SK_SELECT, .cat = cat_, .slot = slot_, .byte = byte_, \
      .shift = sh_, .bits = bits_, .opts = opts_, .n_opts = N(opts_), .cond = { __VA_ARGS__ } }
#define TOG(id_, lab_, cat_, slot_, byte_, ...) \
    { .id = id_, .label = lab_, .kind = SK_TOGGLE, .cat = cat_, .slot = slot_, .byte = byte_, \
      .bits = 8, .cond = { __VA_ARGS__ } }
#define TOGB(id_, lab_, cat_, slot_, byte_, bit_, ...) \
    { .id = id_, .label = lab_, .kind = SK_TOGGLE, .cat = cat_, .slot = slot_, .byte = byte_, \
      .shift = bit_, .bits = 1, .cond = { __VA_ARGS__ } }
#define RNG(id_, lab_, cat_, slot_, byte_, sh_, bits_, enc_, min_, max_, step_, ...) \
    { .id = id_, .label = lab_, .kind = SK_RANGE, .cat = cat_, .slot = slot_, .byte = byte_, \
      .shift = sh_, .bits = bits_, .enc = enc_, .min = min_, .max = max_, .step = step_, \
      .cond = { __VA_ARGS__ } }
#define INFOS(id_, lab_, slot_, byte_, sh_, bits_, info_, ...) \
    { .id = id_, .label = lab_, .kind = SK_INFO, .cat = CAT_SOUND, .slot = slot_, .byte = byte_, \
      .shift = sh_, .bits = bits_, .info = info_, __VA_ARGS__ }
#define INFO(id_, lab_, slot_, byte_, info_, ...) \
    { .id = id_, .label = lab_, .kind = SK_INFO, .cat = CAT_INFO, .slot = slot_, .byte = byte_, \
      .bits = 8, .info = info_, __VA_ARGS__ }

/* Flags (common/modules/flag.rs). */
#define F_TOUCH_TONE     TOG("TouchTone", "Touch tone", CAT_GENERAL, SL_TOUCH_TONE, 0)
#define F_GAMING         TOG("GamingMode", "Gaming mode", CAT_GENERAL, SL_GAMING_MODE, 0)
#define F_SOUND_LEAK     TOG("SoundLeakCompensation", "Sound leak compensation", CAT_GENERAL, SL_SOUND_LEAK, 0)
#define F_SURROUND       TOG("SurroundSound", "Surround sound", CAT_GENERAL, SL_SURROUND, 0)
#define F_AUTO_PLAY      TOG("AutoPlayPause", "Auto play/pause", CAT_GENERAL, SL_AUTO_PLAY, 0)
#define F_WEARING_TONE   TOG("WearingTone", "Wearing tone", CAT_GENERAL, SL_WEARING_TONE, 0)
#define F_TOUCH_LOCK     TOG("TouchLock", "Touch lock", CAT_GENERAL, SL_TOUCH_LOCK, 0)
#define F_LOW_BATTERY    TOG("LowBatteryPrompt", "Low battery prompt", CAT_GENERAL, SL_LOW_BATTERY, 0)
#define F_WEARING_DET    TOG("WearingDetection", "Wearing detection", CAT_GENERAL, SL_WEARING_DETECTION, 0)
#define F_VOICE_PROMPT   TOG("VoicePrompt", "Voice prompt", CAT_GENERAL, SL_VOICE_PROMPT, 0)
#define F_LDAC           TOG("Ldac", "LDAC", CAT_GENERAL, SL_LDAC, 0)
#define F_BUTTONS        { .id = "ButtonsEnabled", .label = "Buttons", .kind = SK_TOGGLE, .cat = CAT_GENERAL, \
                           .slot = SL_BUTTONS_OFF, .bits = 8, .enc = ENC_INVERT }
#define F_DUAL_CONN      TOG("DualConnections", "Dual connections", CAT_GENERAL, SL_DUAL_CONN, 0)

#define G_TOUCH_TONE     { SL_TOUCH_TONE, 1, 0x01, 0x83, 0 }
#define G_GAMING         { SL_GAMING_MODE, 1, 0x01, 0x87, 0 }
#define G_SOUND_LEAK     { SL_SOUND_LEAK, 1, 0x10, 0x86, 0 }
#define G_SURROUND       { SL_SURROUND, 1, 0x02, 0x86, 0 }
#define G_AUTO_PLAY      { SL_AUTO_PLAY, 1, 0x01, 0x81, 0 }
#define G_WEARING_TONE   { SL_WEARING_TONE, 1, 0x01, 0x8c, 0 }
#define G_TOUCH_LOCK     { SL_TOUCH_LOCK, 1, 0x04, 0x86, 0 }
#define G_LOW_BATTERY    { SL_LOW_BATTERY, 1, 0x10, 0x82, 0 }
#define G_WEARING_DET    { SL_WEARING_DETECTION, 1, 0x01, 0x81, 0 }
#define G_VOICE_PROMPT   { SL_VOICE_PROMPT, 1, 0x01, 0x90, 0 }
#define G_LDAC           { SL_LDAC, 1, 0x01, 0xff, 0 }
#define G_BUTTONS        { SL_BUTTONS_OFF, 1, 0x10, 0x94, 0 }
#define G_DUAL_CONN      { SL_DUAL_CONN, 1, 0x0b, 0x84, 0 }
#define G_APO            { SL_APO, 2, 0x01, 0x86, 0 }
#define G_CYCLE          { SL_CYCLE, 1, 0x06, 0x82, 0 }
#define G_LIMIT          { SL_LIMIT, 2, 0x20, 0x82, 0 }, { SL_X5, 1, 0x20, 0x81, 0 }
#define G_EQ             { SL_EQ, 0, 0, 0, group_eq }
#define G_SOUND_MODES    { SL_SOUND_MODES, 0, 0x06, 0x81, 0 }

/* AutoPowerOff (common/modules/auto_power_off). */
#define S_APO(opts_) \
    { .id = "AutoPowerOff", .label = "Auto power off", .kind = SK_APO, .cat = CAT_GENERAL, \
      .slot = SL_APO, .bits = 8, .opts = opts_, .n_opts = N(opts_) }
/* LimitHighVolume (common/modules/limit_high_volume): the refresh rate has its own command, so it
 * is its own slot (SL_X5, the byte after enabled and dB). */
#define S_LIMIT \
    TOG("LimitHighVolume", "Volume limit", CAT_GENERAL, SL_LIMIT, 0), \
    RNG("LimitHighVolumeDbLimit", "Limit (dB)", CAT_GENERAL, SL_LIMIT, 1, 0, 8, ENC_DIRECT, 75, 100, 5), \
    SEL("LimitHighVolumeRefreshRate", "Limit refresh", CAT_GENERAL, SL_X5, 0, O_REFRESH)
/* AmbientSoundModeCycle (bits: noise canceling, transparency, normal). */
#define S_CYCLE \
    TOGB("NoiseCancelingModeInCycle", "ANC in cycle", CAT_GENERAL, SL_CYCLE, 0, 0), \
    TOGB("TransparencyModeInCycle", "Transparency in cycle", CAT_GENERAL, SL_CYCLE, 0, 1), \
    TOGB("NormalModeInCycle", "Normal in cycle", CAT_GENERAL, SL_CYCLE, 0, 2)

/* Battery and firmware information. INFO_LEVEL: .min = max level, .max = level offset. */
#define S_BATT_SINGLE(max_, offset_) \
    INFO("BatteryLevel", "Battery", SL_BATT, 0, INFO_LEVEL, .min = max_, .max = offset_), \
    INFO("IsCharging", "Charging", SL_BATT, 1, INFO_YESNO)
#define S_BATT_LEVEL(max_, offset_) \
    INFO("BatteryLevel", "Battery", SL_BATT, 0, INFO_LEVEL, .min = max_, .max = offset_)
#define S_BATT_DUAL(max_, offset_) \
    INFO("BatteryLevelLeft", "Left", SL_BATT_DUAL, 0, INFO_LEVEL, .min = max_, .max = offset_), \
    INFO("BatteryLevelRight", "Right", SL_BATT_DUAL, 1, INFO_LEVEL, .min = max_, .max = offset_), \
    INFO("IsChargingLeft", "Left charging", SL_BATT_DUAL, 2, INFO_YESNO), \
    INFO("IsChargingRight", "Right charging", SL_BATT_DUAL, 3, INFO_YESNO)
#define S_BATT_LEVELS(max_, offset_) \
    INFO("BatteryLevelLeft", "Left", SL_BATT_LEVELS, 0, INFO_LEVEL, .min = max_, .max = offset_), \
    INFO("BatteryLevelRight", "Right", SL_BATT_LEVELS, 1, INFO_LEVEL, .min = max_, .max = offset_)
#define S_CASE(max_, offset_) \
    INFO("CaseBatteryLevel", "Case", SL_CASE, 0, INFO_LEVEL, .min = max_, .max = offset_)
#define S_TWS \
    INFO("HostDevice", "Host", SL_TWS, 0, INFO_HOST), \
    INFO("TwsStatus", "Earbuds", SL_TWS, 1, INFO_TWS)
#define S_FW \
    INFO("FirmwareVersion", "Firmware", SL_FW, 0, INFO_FW, .len = 5), \
    INFO("SerialNumber", "Serial", SL_SERIAL, 0, INFO_TEXT, .len = 16)
#define S_FW_DUAL \
    INFO("FirmwareVersionLeft", "Firmware L", SL_FW_DUAL, 0, INFO_FW, .len = 5), \
    INFO("FirmwareVersionRight", "Firmware R", SL_FW_DUAL, 5, INFO_FW, .len = 5), \
    INFO("SerialNumber", "Serial", SL_SERIAL, 0, INFO_TEXT, .len = 16)

#define S_EQ \
    { .id = "PresetEqualizerProfile", .label = "Equalizer", .kind = SK_EQ_PRESET, .cat = CAT_EQ, \
      .slot = SL_EQ, .bits = 8 }, \
    { .id = "VolumeAdjustments", .label = "Custom", .kind = SK_EQ_BANDS, .cat = CAT_EQ, \
      .slot = SL_EQ, .bits = 8 }

/* ---- layout helpers (common/structures) ----------------------------------------------------- */
#define EQ_BYTES(ch, bands)   (2u + (ch) * (bands))     /* EqualizerConfiguration */
#define BASIC_HEAR_ID         (1u + 2u * 8u + 4u)        /* BasicHearId<_, 8>: always two channels */
#define CUSTOM_HEAR_ID(ch, b) (1u + (ch) * (b) + 4u + 1u + 1u + (ch) * (b))   /* CustomHearId::take */
#define CUSTOM_HEAR_ID_END(ch, b) (1u + (ch) * (b) + 4u + 1u + (ch) * (b) + 2u) /* ..._music_genre_at_end */
#define COMMON_BUTTONS        12u                        /* button_configuration::COMMON_SETTINGS */

static void local(scq_cur_t *c, unsigned slot, unsigned at, unsigned len)
{
    c->lo->off[slot] = (int16_t)(SCQ_LOCAL + at);
    c->lo->len[slot] = (uint8_t)len;
}

static int done(scq_cur_t *c) { return c->ok; }

static int same_bytes(const uint8_t *a, const uint8_t *b, unsigned n)
{
    for (unsigned i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}

/* ---- equalizer packets ------------------------------------------------------------------------ */
static const uint16_t k_hz_common[8] = { 100, 200, 400, 800, 1600, 3200, 6400, 12800 };

extern const scq_preset_t scq_presets_common_settings[], scq_presets_common_settings_type_2[];
extern const unsigned scq_presets_common_settings_count, scq_presets_common_settings_type_2_count;

static unsigned group_eq(const scq_dev_t *d, const uint8_t *cur, const uint8_t *want,
                         uint8_t *out, unsigned cap)
{
    (void)cur;
    return d->model->eq->build(d, want, out, cap);
}

static const uint8_t *eq_at(const scq_dev_t *d, const uint8_t *st) { return scq_slot(d, st, SL_EQ); }

/* set_equalizer: 02 81 | EqualizerConfiguration */
static unsigned eq_plain(const scq_dev_t *d, const uint8_t *st, uint8_t *out, unsigned cap)
{
    uint8_t b[64];
    unsigned n = 0;
    b[n++] = eq_at(d, st)[0];
    b[n++] = eq_at(d, st)[1];
    n += scq_put_eq_bands(d, st, b + n, 0);
    return scq_emit(out, cap, d, 0x02, 0x81, b, n);
}

/* set_equalizer_with_drc: 02 83 | EqualizerConfiguration | DRC of each channel */
static unsigned eq_drc(const scq_dev_t *d, const uint8_t *st, uint8_t *out, unsigned cap)
{
    uint8_t b[96];
    unsigned n = 0;
    b[n++] = eq_at(d, st)[0];
    b[n++] = eq_at(d, st)[1];
    n += scq_put_eq_bands(d, st, b + n, 0);
    n += scq_put_eq_bands(d, st, b + n, 1);
    return scq_emit(out, cap, d, 0x02, 0x83, b, n);
}

/* A CommonVolumeAdjustments<B> as a set packet sends it back: parsed (first byte 0xff: absent) and
 * re-encoded, so values above 134 become 134 (0xfe). none_last0: an absent one is ff.. 00. */
static unsigned put_vol(uint8_t *o, const uint8_t *raw, unsigned bands, int none_last0)
{
    if (raw[0] == 0xff) {
        for (unsigned i = 0; i < bands; i++) o[i] = 0xff;
        if (none_last0) o[bands - 1] = 0;
    } else {
        for (unsigned i = 0; i < bands; i++) o[i] = raw[i] > 0xfe ? 0xfe : raw[i];
    }
    return bands;
}

/* SetEqualizerAndCustomHearId (common/packet/outbound/set_equalizer_and_custom_hear_id.rs), with the
 * hear id read from a CustomHearId::take block (hid_end 0) or a ..._music_genre_at_end one (1), or
 * a BasicHearId (hid_basic) with the rest defaulted. HearID is switched off. */
static unsigned eq_hear_id(const scq_dev_t *d, const uint8_t *st, uint8_t *out, unsigned cap,
                           int hid_kind, int force_supports)
{
    enum { HID_TAKE, HID_END, HID_BASIC };
    const scq_eq_t *eq = d->model->eq;
    const uint8_t *h = scq_slot(d, st, SL_HEAR_ID);
    const uint8_t *age = scq_slot(d, st, SL_AGE);
    const uint8_t *gender = scq_slot(d, st, SL_GENDER);
    unsigned C = eq->channels, Bn = eq->bands;
    /* AgeRange and Gender default to 0 for models whose state packet lacks them */
    uint8_t age_v = age ? age[0] : 0, gender_v = gender ? gender[0] : 0;
    int supports = age_v != 0xff || force_supports;
    uint8_t b[200];
    unsigned n = 0;
    /* hear id fields */
    const uint8_t *vols = h + 1, *cvols = 0;
    const uint8_t *time = h + 1 + C * Bn;
    uint8_t type = 0;
    uint16_t genre = 0;
    if (hid_kind == HID_TAKE) {
        type = time[4];
        genre = time[5];
        cvols = time + 6;
    } else if (hid_kind == HID_END) {
        type = time[4];
        cvols = time + 5;
        genre = (uint16_t)(cvols[C * Bn] | (cvols[C * Bn + 1] << 8));
    } else {
        vols = h + 1;
        time = h + 1 + 2 * 8;
    }
    b[n++] = eq_at(d, st)[0];
    b[n++] = eq_at(d, st)[1];
    if (supports) { b[n++] = (uint8_t)(genre & 0xff); b[n++] = (uint8_t)(genre >> 8); }
    n += scq_put_eq_bands(d, st, b + n, 0);
    b[n++] = supports ? gender_v : 0xff;
    b[n++] = supports ? age_v : 0xff;
    b[n++] = 0;
    if (supports) {
        for (unsigned c = 0; c < C; c++) n += put_vol(b + n, vols + c * Bn, Bn, 0);
        for (unsigned i = 0; i < 4; i++) b[n++] = time[i];
    } else {
        for (unsigned i = 0; i < C * Bn; i++) b[n++] = 0xff;
        for (unsigned i = 0; i < 4; i++) b[n++] = 0;
    }
    b[n++] = type;
    if (supports) {
        for (unsigned c = 0; c < C; c++) {
            if (cvols) n += put_vol(b + n, cvols + c * Bn, Bn, 0);
            else { for (unsigned i = 0; i < Bn; i++) b[n++] = 0xff; }
        }
    } else {
        for (unsigned i = 0; i < C * Bn; i++) b[n++] = 0xff;
    }
    n += scq_put_eq_bands(d, st, b + n, 1);
    return scq_emit(out, cap, d, 0x03, supports ? 0x87 : 0x86, b, n);
}

static unsigned eq_hid_take(const scq_dev_t *d, const uint8_t *st, uint8_t *o, unsigned cap)
{ return eq_hear_id(d, st, o, cap, 0, 0); }
static unsigned eq_hid_end_forced(const scq_dev_t *d, const uint8_t *st, uint8_t *o, unsigned cap)
{ return eq_hear_id(d, st, o, cap, 1, 1); }
static unsigned eq_hid_end(const scq_dev_t *d, const uint8_t *st, uint8_t *o, unsigned cap)
{ return eq_hear_id(d, st, o, cap, 1, 0); }
static unsigned eq_hid_basic(const scq_dev_t *d, const uint8_t *st, uint8_t *o, unsigned cap)
{ return eq_hear_id(d, st, o, cap, 2, 0); }

#define EQ_COMMON(name_, ch_, bands_, presets_, build_, tws_) \
    static const scq_eq_t name_ = { \
        .channels = ch_, .bands = bands_, .visible = 8, .fraction = 1, .min = -120, .max = 134, \
        .edit_min = -60, .edit_max = 60, .custom_id = 0xfefe, .preset_id_bytes = 2, \
        .needs_tws = tws_, .presets = scq_presets_##presets_, .n_presets = &scq_presets_##presets_##_count, \
        .band_hz = k_hz_common, .build = build_ }

/* ---- sound modes, version 1 (common/modules/sound_modes) -------------------------------------- */
/* SoundModes: ambient, noise canceling mode, transparency mode, custom noise canceling (4 bytes).
 * Changing the noise canceling mode outside noise canceling: switch to noise canceling first, then
 * back (state_modifier.rs). */
static unsigned sound_modes_v1(const scq_dev_t *d, const uint8_t *cur, const uint8_t *want,
                               uint8_t *out, unsigned cap)
{
    const uint8_t *c = scq_slot(d, cur, SL_SOUND_MODES), *t = scq_slot(d, want, SL_SOUND_MODES);
    unsigned n = 0;
    int needs_nc = c[0] != 0 && c[1] != t[1];
    if (needs_nc) {
        uint8_t s[4] = { 0, c[1], c[2], c[3] };
        n += scq_emit(out + n, cap - n, d, 0x06, 0x81, s, 4);
    }
    {
        uint8_t s[4] = { needs_nc ? 0 : t[0], t[1], t[2], t[3] };
        n += scq_emit(out + n, cap - n, d, 0x06, 0x81, s, 4);
    }
    if (needs_nc) n += scq_emit(out + n, cap - n, d, 0x06, 0x81, t, 4);
    return n;
}
#define G_SOUND_MODES_V1 { SL_SOUND_MODES, 4, 0x06, 0x81, sound_modes_v1 }

#define SM1_AMBIENT(opts_) SEL("AmbientSoundMode", "Mode", CAT_SOUND, SL_SOUND_MODES, 0, opts_)
#define SM1_NC(opts_)      SEL("NoiseCancelingMode", "Noise canceling", CAT_SOUND, SL_SOUND_MODES, 1, opts_)
#define SM1_TRANSP         SEL("TransparencyMode", "Transparency", CAT_SOUND, SL_SOUND_MODES, 2, O_TRANSPARENCY)
#define SM1_CUSTOM_NC(nc_idx) \
    RNG("CustomNoiseCanceling", "Custom strength", CAT_SOUND, SL_SOUND_MODES, 3, 0, 8, ENC_DIRECT, 0, 10, 1, \
        IF(nc_idx, B(3)))

/* ============================================================================================== */
/* A3004 Soundcore Q20i                                                                           */
/* SingleBattery, FirmwareVersion, SerialNumber, CommonEqualizerConfiguration<1, 10>, SoundModes   */
static int a3004_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_BATT, 2);
    scq_at(&c, SL_FW, 5);
    scq_at(&c, SL_SERIAL, 16);
    scq_at(&c, SL_EQ, EQ_BYTES(1, 10));
    scq_at(&c, SL_SOUND_MODES, 4);
    return done(&c);
}
EQ_COMMON(a3004_eq, 1, 10, common_settings, eq_drc, 0);
static const scq_setting_t a3004_settings[] = {
    SM1_AMBIENT(O_AMBIENT), S_EQ, S_BATT_SINGLE(5, 0), S_FW,
};
static const scq_group_t a3004_groups[] = { G_SOUND_MODES_V1, G_EQ };
static const scq_model_t m_a3004 = { "A3004", "Soundcore Q20i", 0, a3004_layout,
    a3004_settings, N(a3004_settings), a3004_groups, N(a3004_groups), &a3004_eq, 4, 0 };

/* ============================================================================================== */
/* A3005 Soundcore Q11i                                                                           */
/* SingleBattery, FirmwareVersion, SerialNumber, EQ<1, 10>, 6 unknown, dual connections, 4 unknown,
 * AutoPowerOff                                                                                    */
extern const scq_preset_t scq_presets_a3005_equalizer_settings[];
extern const unsigned scq_presets_a3005_equalizer_settings_count;
static int a3005_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_BATT, 2);
    scq_at(&c, SL_FW, 5);
    scq_at(&c, SL_SERIAL, 16);
    scq_at(&c, SL_EQ, EQ_BYTES(1, 10));
    scq_skip(&c, 6);
    scq_at(&c, SL_DUAL_CONN, 1);
    scq_skip(&c, 4);
    scq_at(&c, SL_APO, 2);
    return done(&c);
}
EQ_COMMON(a3005_eq, 1, 10, a3005_equalizer_settings, eq_drc, 0);
static const scq_setting_t a3005_settings[] = {
    S_EQ, F_DUAL_CONN, S_APO(O_APO_HALF_HOUR), S_BATT_SINGLE(10, 1), S_FW,
};
static const scq_group_t a3005_groups[] = { G_EQ, G_DUAL_CONN, G_APO };
static const scq_model_t m_a3005 = { "A3005", "Soundcore Q11i", 0, a3005_layout,
    a3005_settings, N(a3005_settings), a3005_groups, N(a3005_groups), &a3005_eq, 0, 0 };

/* ============================================================================================== */
/* A3027 Soundcore Life Q35 (and A3030 Life Tune Pro)                                              */
/* SingleBattery, EQ<1, 8>, Gender, AgeRange, BasicHearId, SoundModes, FirmwareVersion,
 * SerialNumber, WearingDetection, optional touch byte                                             */
static int a3027_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_BATT, 2);
    scq_at(&c, SL_EQ, EQ_BYTES(1, 8));
    scq_at(&c, SL_GENDER, 1);
    scq_at(&c, SL_AGE, 1);
    scq_at(&c, SL_HEAR_ID, BASIC_HEAR_ID);
    scq_at(&c, SL_SOUND_MODES, 4);
    scq_at(&c, SL_FW, 5);
    scq_at(&c, SL_SERIAL, 16);
    scq_at(&c, SL_WEARING_DETECTION, 1);
    return done(&c);
}
EQ_COMMON(a3027_eq, 1, 8, common_settings, eq_plain, 0);
enum { A3027_NC = 1 };
static const scq_setting_t a3027_settings[] = {
    SM1_AMBIENT(O_AMBIENT), SM1_NC(O_NC_SCENE), S_EQ, F_WEARING_DET, S_BATT_SINGLE(5, 0), S_FW,
};
static const scq_group_t a3027_groups[] = { G_SOUND_MODES_V1, G_EQ, G_WEARING_DET };
static const scq_model_t m_a3027 = { "A3027", "Soundcore Life Q35", 0, a3027_layout,
    a3027_settings, N(a3027_settings), a3027_groups, N(a3027_groups), &a3027_eq, 4, 0 };
static const scq_model_t m_a3030 = { "A3030", "Soundcore Life Tune Pro", 0, a3027_layout,
    a3027_settings, N(a3027_settings), a3027_groups, N(a3027_groups), &a3027_eq, 4, 0 };

/* ============================================================================================== */
/* A3028 Soundcore Life Q30 (and A3029 Life Tune)                                                 */
/* as A3027 up to SerialNumber, then optional ExtraFields: unknown, touch, dual connections,
 * AutoPowerOff, two prompt tones                                                                  */
static int a3028_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_BATT, 2);
    scq_at(&c, SL_EQ, EQ_BYTES(1, 8));
    scq_at(&c, SL_GENDER, 1);
    scq_at(&c, SL_AGE, 1);
    scq_at(&c, SL_HEAR_ID, BASIC_HEAR_ID);
    scq_at(&c, SL_SOUND_MODES, 4);
    scq_at(&c, SL_FW, 5);
    scq_at(&c, SL_SERIAL, 16);
    if (!c.ok) return 0;
    if (scq_left(&c) >= 7) {
        scq_skip(&c, 3);
        scq_at(&c, SL_APO, 2);
    }
    return 1;
}
EQ_COMMON(a3028_eq, 1, 8, common_settings, eq_plain, 0);
static const scq_setting_t a3028_settings[] = {
    SM1_AMBIENT(O_AMBIENT), SM1_NC(O_NC_SCENE), S_EQ, S_APO(O_APO_HALF_HOUR), S_BATT_SINGLE(5, 0), S_FW,
};
static const scq_group_t a3028_groups[] = { G_SOUND_MODES_V1, G_EQ, G_APO };
static const scq_model_t m_a3028 = { "A3028", "Soundcore Life Q30", 0, a3028_layout,
    a3028_settings, N(a3028_settings), a3028_groups, N(a3028_groups), &a3028_eq, 4, 0 };
static const scq_model_t m_a3029 = { "A3029", "Soundcore Life Tune", 0, a3028_layout,
    a3028_settings, N(a3028_settings), a3028_groups, N(a3028_groups), &a3028_eq, 4, 0 };

/* ============================================================================================== */
/* A3031 Soundcore Vortex                                                                         */
/* TwsStatus, DualBattery, EQ<2, 8>, buttons (12), SoundModes, side tone, TouchTone, AutoPowerOff;
 * serial and firmware from 0x01 0x05                                                              */
static int a3031_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_at(&c, SL_EQ, EQ_BYTES(2, 8));
    scq_skip(&c, COMMON_BUTTONS);
    scq_at(&c, SL_SOUND_MODES, 4);
    scq_skip(&c, 1);
    scq_at(&c, SL_TOUCH_TONE, 1);
    scq_at(&c, SL_APO, 2);
    local(&c, SL_FW_DUAL, 0, 10);
    local(&c, SL_SERIAL, 10, 16);
    return done(&c);
}
EQ_COMMON(a3031_eq, 2, 8, common_settings, eq_plain, 1);
static const scq_setting_t a3031_settings[] = {
    SM1_AMBIENT(O_AMBIENT), SM1_NC(O_NC_SCENE), S_EQ, S_APO(O_APO_HALF_HOUR), F_TOUCH_TONE,
    S_TWS, S_BATT_DUAL(5, 0), S_FW_DUAL,
};
static const scq_group_t a3031_groups[] = { G_SOUND_MODES_V1, G_EQ, G_APO, G_TOUCH_TONE };
static const scq_model_t m_a3031 = { "A3031", "Soundcore Vortex", MF_ASK_SERIAL, a3031_layout,
    a3031_settings, N(a3031_settings), a3031_groups, N(a3031_groups), &a3031_eq, 4, 0 };

/* ============================================================================================== */
/* A3033 Soundcore Life 2 Neo                                                                     */
/* SingleBattery, EQ<1, 8>, FirmwareVersion, SerialNumber, WearingDetection                        */
static int a3033_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_BATT, 2);
    scq_at(&c, SL_EQ, EQ_BYTES(1, 8));
    scq_at(&c, SL_FW, 5);
    scq_at(&c, SL_SERIAL, 16);
    scq_at(&c, SL_WEARING_DETECTION, 1);
    return done(&c);
}
EQ_COMMON(a3033_eq, 1, 8, common_settings, eq_plain, 0);
static const scq_setting_t a3033_settings[] = { S_EQ, F_WEARING_DET, S_BATT_SINGLE(5, 0), S_FW };
static const scq_group_t a3033_groups[] = { G_EQ, G_WEARING_DET };
static const scq_model_t m_a3033 = { "A3033", "Soundcore Life 2 Neo", 0, a3033_layout,
    a3033_settings, N(a3033_settings), a3033_groups, N(a3033_groups), &a3033_eq, 0, 0 };

/* ============================================================================================== */
/* A3955 Soundcore P40i                                                                           */
/* TwsStatus, DualBattery, DualFirmwareVersion, SerialNumber, 5 unknown, CaseBatteryLevel,
 * EQ<2, 10>, hear id state, CustomHearId (genre at end), 1, buttons (8), AmbientSoundModeCycle,
 * sound modes (7), 6, AncPersonalizedToEarCanal, 1, TouchTone, dual connections,
 * LimitHighVolume, AutoPowerOff, 1, LowBatteryPrompt                                              */
static int a3955_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_at(&c, SL_FW_DUAL, 10);
    scq_at(&c, SL_SERIAL, 16);
    scq_skip(&c, 5);
    scq_at(&c, SL_CASE, 1);
    scq_at(&c, SL_EQ, EQ_BYTES(2, 10));
    scq_at(&c, SL_HEAR_ID_STATE, 1);
    scq_at(&c, SL_HEAR_ID, CUSTOM_HEAR_ID_END(2, 10));
    scq_skip(&c, 1);
    scq_skip(&c, 8);
    scq_at(&c, SL_CYCLE, 1);
    scq_at(&c, SL_SOUND_MODES, 7);
    scq_skip(&c, 6);
    scq_at(&c, SL_X0, 1);                       /* AncPersonalizedToEarCanal */
    scq_skip(&c, 1);
    scq_at(&c, SL_TOUCH_TONE, 1);
    scq_at(&c, SL_DUAL_CONN, 1);
    scq_at(&c, SL_LIMIT, 2);
    scq_at(&c, SL_X5, 1);
    scq_at(&c, SL_APO, 2);
    scq_skip(&c, 1);
    scq_at(&c, SL_LOW_BATTERY, 1);
    local(&c, SL_X1, 0, 1);                     /* ImmersiveExperience: not in the state packet */
    return done(&c);
}

/* a3955 set_equalizer_configuration: 03 87. An uninitialised hear id (state byte 0xff) counts as an
 * empty one (state_update.rs). */
static unsigned a3955_eq_build(const scq_dev_t *d, const uint8_t *st, uint8_t *out, unsigned cap)
{
    const uint8_t *init = scq_slot(d, st, SL_HEAR_ID_STATE);
    const uint8_t *h = scq_slot(d, st, SL_HEAR_ID);
    int ok = init[0] != 0xff;
    uint8_t b[160];
    unsigned n = 0;
    b[n++] = eq_at(d, st)[0];
    b[n++] = eq_at(d, st)[1];
    b[n++] = ok ? h[46] : 0;                     /* favorite music genre (le16) */
    b[n++] = ok ? h[47] : 0;
    n += scq_put_eq_bands(d, st, b + n, 0);
    b[n++] = ok ? 0x00 : 0xff;
    b[n++] = ok ? 0x00 : 0xff;
    b[n++] = 0;                                  /* hear id off */
    for (unsigned ch = 0; ch < 2; ch++) {
        if (ok) n += put_vol(b + n, h + 1 + ch * 10, 10, 1);
        else { for (unsigned i = 0; i < 9; i++) b[n++] = 0xff; b[n++] = 0; }
    }
    for (unsigned i = 0; i < 4; i++) b[n++] = ok ? h[21 + i] : 0;
    b[n++] = ok ? h[25] : 0;
    for (unsigned ch = 0; ch < 2; ch++) {
        if (ok) n += put_vol(b + n, h + 26 + ch * 10, 10, 1);
        else { for (unsigned i = 0; i < 9; i++) b[n++] = 0xff; b[n++] = 0; }
    }
    n += scq_put_eq_bands(d, st, b + n, 1);
    b[n++] = 0;
    return scq_emit(out, cap, d, 0x03, 0x87, b, n);
}
EQ_COMMON(a3955_eq, 2, 10, common_settings_type_2, a3955_eq_build, 0);

static const scq_opt_t O_A3955_NC_MODE[] = {
    { "Adaptive", "Adaptive", 1 }, { "MultiScene", "Scene", 2 }, { "Manual", "Manual", 0 },
};
static const scq_opt_t O_A3955_ADAPTIVE[] = {
    { "Weak", "Weak", 1 }, { "Moderate", "Medium", 2 }, { "Strong", "Strong", 3 },
};
static const scq_opt_t O_IMMERSIVE[] = {
    { "Disabled", "Off", 0 }, { "GamingMode", "Gaming", 1 }, { "MovieMode", "Movie", 2 },
};
#define SM_WIND_DETECTED_A3955 \
    { .id = "WindNoiseDetected", .label = "Wind detected", .kind = SK_INFO, .cat = CAT_SOUND, \
      .slot = SL_SOUND_MODES, .byte = 4, .shift = 1, .bits = 1, .info = INFO_BOOL }
/* a3955 SoundModes: ambient, manual << 4 | adaptive, transparency, noise canceling mode, wind noise,
 * adaptive sensitivity, multi-scene */
enum { A3955_AMB, A3955_NC };
static const scq_setting_t a3955_settings[] = {
    SEL("AmbientSoundMode", "Mode", CAT_SOUND, SL_SOUND_MODES, 0, O_AMBIENT),
    SEL("NoiseCancelingMode", "Noise canceling", CAT_SOUND, SL_SOUND_MODES, 3, O_A3955_NC_MODE,
        IF(A3955_AMB, B(0))),
    SELB("AdaptiveNoiseCanceling", "Adaptive", CAT_SOUND, SL_SOUND_MODES, 1, 0, 4, O_A3955_ADAPTIVE,
         IF(A3955_AMB, B(0)), IF(A3955_NC, B(1))),
    SEL("MultiSceneNoiseCanceling", "Scene", CAT_SOUND, SL_SOUND_MODES, 6, O_NC_SCENE,
        IF(A3955_AMB, B(0)), IF(A3955_NC, B(2))),
    RNG("ManualNoiseCanceling", "Strength", CAT_SOUND, SL_SOUND_MODES, 1, 4, 4, ENC_DIRECT, 1, 5, 1,
        IF(A3955_AMB, B(0)), IF(A3955_NC, B(0))),
    SEL("TransparencyMode", "Transparency", CAT_SOUND, SL_SOUND_MODES, 2, O_TRANSPARENCY,
        IF(A3955_AMB, B(1))),
    TOGB("WindNoiseSuppression", "Wind reduction", CAT_SOUND, SL_SOUND_MODES, 4, 0, IF(A3955_AMB, B(0) | B(1))),
    SM_WIND_DETECTED_A3955,
    TOG("AncPersonalizedToEarCanal", "Personalized ANC", CAT_SOUND, SL_X0, 0),
    S_EQ,
    S_CYCLE,
    S_LIMIT,
    F_DUAL_CONN,
    SEL("ImmersiveExperience", "Immersive", CAT_SOUND, SL_X1, 0, O_IMMERSIVE),
    S_APO(O_APO_10_60),
    F_TOUCH_TONE,
    F_LOW_BATTERY,
    S_TWS, S_BATT_DUAL(5, 0), S_CASE(5, 0), S_FW_DUAL,
};
/* a3955 SoundModes fields, in declaration order, with their migration requirements */
static const scq_migration_t a3955_mig = { 8, {
    { 0, 0, 8, -1, 0 },                 /* ambient sound mode */
    { 2, 0, 8, 0, B(1) },               /* transparency mode: in transparency */
    { 3, 0, 8, 0, B(0) },               /* noise canceling mode: in noise canceling */
    { 1, 0, 4, 2, B(1) },               /* adaptive: adaptive */
    { 1, 4, 4, 2, B(0) },               /* manual: manual */
    { 6, 0, 8, 2, B(2) },               /* multi scene: multi scene */
    { 4, 0, 8, 0, B(0) | B(1) },        /* wind noise */
    { 5, 0, 8, 2, B(1) },               /* adaptive sensitivity: adaptive */
}, 0 };
#define G_SOUND_MODES_STEPS { SL_SOUND_MODES, 0, 0x06, 0x81, scq_sound_modes_steps }
static const scq_group_t a3955_groups[] = {
    G_SOUND_MODES_STEPS, { SL_X0, 1, 0x03, 0x90, 0 }, G_EQ, G_CYCLE, G_LIMIT, G_DUAL_CONN,
    { SL_X1, 1, 0x12, 0x81, 0 }, G_APO, G_TOUCH_TONE, G_LOW_BATTERY,
};
static const scq_model_t m_a3955 = { "A3955", "Soundcore P40i", 0, a3955_layout,
    a3955_settings, N(a3955_settings), a3955_groups, N(a3955_groups), &a3955_eq, 7, &a3955_mig };

/* ---- set equalizer and hear id, as most newer models send it (03 87) -------------------------- */
/* The bodies differ between models in small ways; p says how. HearID is always sent off. */
enum { HL_END, HL_ONE_BYTE_GENRE, HL_A3040 };              /* hear id layout in the state */
enum { MID_00, MID_FF, MID_INIT, MID_D1402, MID_A3040 };    /* the two bytes after the equalizer */
enum { TAIL_DRC, TAIL_DRC_B9, TAIL_PLAIN, TAIL_INTERLEAVE, TAIL_DRC_CH1_X2 };
typedef struct {
    uint8_t layout, hear_ch, mid, none_last0, tail, trailing;
} hid_pkt_t;

static unsigned eq_hid_pkt(const scq_dev_t *d, const uint8_t *st, uint8_t *out, unsigned cap,
                           const hid_pkt_t *p)
{
    const scq_eq_t *eq = d->model->eq;
    const uint8_t *h = scq_slot(d, st, SL_HEAR_ID);
    const uint8_t *init = scq_slot(d, st, SL_HEAR_ID_STATE);
    unsigned B = eq->bands, HC = p->hear_ch, HB = HC * B;
    int ok = !init || init[0] != 0xff;          /* hear id data present */
    const uint8_t *vols = h + 1, *time = h + 1 + HB, *cvols = time + 5;
    unsigned genre;
    uint8_t b[220];
    unsigned n = 0;
    if (p->layout == HL_END) genre = cvols[HB] | (cvols[HB + 1] << 8);
    else if (p->layout == HL_ONE_BYTE_GENRE) genre = cvols[HB];
    else genre = cvols[HB + 10] | (cvols[HB + 11] << 8);
    b[n++] = eq_at(d, st)[0];
    b[n++] = eq_at(d, st)[1];
    b[n++] = ok ? (uint8_t)(genre & 0xff) : 0;
    b[n++] = ok ? (uint8_t)(genre >> 8) : 0;
    if (p->tail == TAIL_DRC_CH1_X2) {                 /* a3040: channel 1 twice */
        n += scq_put_eq_bands(d, st, b + n, 0);
        n += scq_put_eq_bands(d, st, b + n, 0);
    } else {
        n += scq_put_eq_bands(d, st, b + n, 0);
    }
    switch (p->mid) {
    case MID_00: b[n++] = 0; b[n++] = 0; break;
    case MID_FF: b[n++] = 0xff; b[n++] = 0xff; break;
    case MID_INIT: b[n++] = ok ? 0 : 0xff; b[n++] = ok ? 0 : 0xff; break;
    case MID_D1402: b[n++] = scq_slot(d, st, SL_X4)[0]; b[n++] = scq_slot(d, st, SL_AGE)[0]; break;
    case MID_A3040: b[n++] = 0; b[n++] = 1; break;
    }
    b[n++] = 0;                                        /* hear id off */
    for (unsigned c = 0; c < HC; c++) {
        if (ok) n += put_vol(b + n, vols + c * B, B, p->none_last0);
        else { for (unsigned i = 0; i < B; i++) b[n++] = 0xff; b[n - 1] = 0; }
    }
    for (unsigned i = 0; i < 4; i++) b[n++] = ok ? time[i] : 0;
    b[n++] = ok ? time[4] : 0;
    for (unsigned c = 0; c < HC; c++) {
        const uint8_t *cv = cvols + (p->layout == HL_A3040 ? 0 : c * B);   /* a3040: left twice */
        if (ok) n += put_vol(b + n, cv, B, p->none_last0);
        else { for (unsigned i = 0; i < B; i++) b[n++] = 0xff; b[n - 1] = 0; }
    }
    switch (p->tail) {
    case TAIL_DRC:
        n += scq_put_eq_bands(d, st, b + n, 1);
        break;
    case TAIL_DRC_B9: {
        unsigned k = scq_put_eq_bands(d, st, b + n, 1);
        for (unsigned c = 0; c < eq->channels; c++) if (B >= 10) b[n + c * B + 9] = 0;
        n += k;
        break;
    }
    case TAIL_PLAIN:
        n += scq_put_eq_bands(d, st, b + n, 0);
        break;
    case TAIL_INTERLEAVE: {
        uint8_t t[40];
        unsigned k = scq_put_eq_bands(d, st, t, 0);
        for (unsigned i = 0; i < k; i++) { b[n++] = t[i]; b[n++] = 0; }
        break;
    }
    case TAIL_DRC_CH1_X2:
        n += scq_put_eq_bands(d, st, b + n, 1);
        n += scq_put_eq_bands(d, st, b + n, 1);
        break;
    }
    for (unsigned i = 0; i < p->trailing; i++) b[n++] = 0;
    return scq_emit(out, cap, d, 0x03, 0x87, b, n);
}

#define HID_BUILDER(fn_, ...) \
    static unsigned fn_(const scq_dev_t *d, const uint8_t *st, uint8_t *o, unsigned cap) \
    { static const hid_pkt_t p = { __VA_ARGS__ }; return eq_hid_pkt(d, st, o, cap, &p); }
HID_BUILDER(eq_a3035, HL_ONE_BYTE_GENRE, 1, MID_FF, 1, TAIL_DRC, 1)
HID_BUILDER(eq_a3040, HL_A3040, 2, MID_A3040, 0, TAIL_DRC_CH1_X2, 1)
HID_BUILDER(eq_a3062, HL_END, 1, MID_00, 0, TAIL_PLAIN, 1)
HID_BUILDER(eq_a3947, HL_ONE_BYTE_GENRE, 2, MID_00, 0, TAIL_DRC_B9, 1)
HID_BUILDER(eq_interleave, HL_END, 2, MID_00, 0, TAIL_INTERLEAVE, 2)
HID_BUILDER(eq_d1402, HL_END, 1, MID_D1402, 1, TAIL_DRC, 1)

/* ---- sound mode option tables for the newer models ----------------------------------------- */
static const scq_opt_t O_NC_CUSTOM_ADAPTIVE[] = { { "Custom", "Custom", 0 }, { "Adaptive", "Adaptive", 1 } };
static const scq_opt_t O_NC_MANUAL_ADAPTIVE[] = { { "Manual", "Manual", 0 }, { "Adaptive", "Adaptive", 1 } };
static const scq_opt_t O_NC_MANUAL_ADAPTIVE_SCENE[] = {
    { "Manual", "Manual", 0 }, { "Adaptive", "Adaptive", 1 }, { "MultiScene", "Scene", 2 },
};
static const scq_opt_t O_NC_A3947[] = {
    { "Manual", "Manual", 0 }, { "Adaptive", "Adaptive", 1 }, { "Transportation", "Transport", 2 },
};
static const scq_opt_t O_NC_A3957[] = { { "Manual", "Manual", 0 }, { "Transportation", "Transport", 2 } };
static const scq_opt_t O_TRANSPORT_A3947[] = {
    { "Plane", "Plane", 0 }, { "Train", "Train", 1 }, { "Bus", "Bus", 2 }, { "Car", "Car", 3 },
};
static const scq_opt_t O_TRANSPORT_A3957[] = { { "Plane", "Plane", 0 }, { "Car", "Car", 3 } };
static const scq_opt_t O_TRANSPARENCY_A3040[] = { { "TalkMode", "Talk", 0 }, { "Manual", "Manual", 1 } };
static const scq_opt_t O_MANUAL_NAMED[] = {          /* ManualNoiseCancelingNamed */
    { "Weak", "Weak", 1 }, { "Moderate", "Moderate", 2 }, { "Strong", "Strong", 3 },
};
static const scq_opt_t O_ADAPTIVE_NOISE_LEVEL[] = {  /* AdaptiveNoiseCancelingNamedNoiseLevel */
    { "LowNoise", "Low noise", 0 }, { "MediumNoise", "Medium noise", 1 }, { "HighNoise", "High noise", 2 },
};
static const scq_opt_t O_ADAPTIVE_STRENGTH[] = {     /* AdaptiveNoiseCancelingNamedStrength */
    { "Weak", "Weak", 0 }, { "Moderate", "Moderate", 1 }, { "Strong", "Strong", 2 },
};
static const scq_opt_t O_AMBIENT_A3954[] = {
    { "NoiseCanceling", "ANC", 0 }, { "Normal", "Normal", 2 }, { "Transparency", "Transp.", 1 },
    { "AirplaneMode", "Airplane", 3 },
};
static const scq_opt_t O_AIRPLANE[] = { { "ManualUpdate", "Manual", 0 }, { "AutomaticUpdate", "Automatic", 1 } };
static const scq_opt_t O_A3116_APO[] = {
    { "FiveMinutes", "5 min", 1 }, { "TenMinutes", "10 min", 2 }, { "ThirtyMintes", "30 min", 3 },
    { "SixtyMinutes", "60 min", 4 },
};

#define SM_AMBIENT        SEL("AmbientSoundMode", "Mode", CAT_SOUND, SL_SOUND_MODES, 0, O_AMBIENT)
#define SM_WIND(byte_, ...) \
    TOGB("WindNoiseSuppression", "Wind reduction", CAT_SOUND, SL_SOUND_MODES, byte_, 0, __VA_ARGS__)
#define SM_WIND_DETECTED(byte_) \
    INFOS("WindNoiseDetected", "Wind detected", SL_SOUND_MODES, byte_, 1, 1, INFO_BOOL)
#define SM_MANUAL_1_5(byte_, sh_, bits_, ...) \
    RNG("ManualNoiseCanceling", "Strength", CAT_SOUND, SL_SOUND_MODES, byte_, sh_, bits_, ENC_DIRECT, 1, 5, 1, __VA_ARGS__)
#define SM_ADAPTIVE_RATIO(byte_) \
    INFOS("AdaptiveNoiseCanceling", "Adaptive level", SL_SOUND_MODES, byte_, 0, 4, INFO_RATIO5)
#define SM_ADAPTIVE_NAMED(byte_, opts_) \
    INFOS("AdaptiveNoiseCanceling", "Adaptive level", SL_SOUND_MODES, byte_, 0, 4, INFO_OPTION, \
          .opts = opts_, .n_opts = N(opts_))
#define AMB_NC    B(0)
#define AMB_T     B(1)

/* ============================================================================================== */
/* A3035 Soundcore Space One                                                                      */
extern const scq_preset_t scq_presets_a3035_equalizer_settings[];
extern const unsigned scq_presets_a3035_equalizer_settings_count;
static int a3035_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_BATT, 1);
    scq_skip(&c, 1);
    scq_at(&c, SL_FW, 5);
    scq_at(&c, SL_SERIAL, 16);
    scq_at(&c, SL_EQ, EQ_BYTES(1, 10));
    scq_skip(&c, 2);
    scq_at(&c, SL_HEAR_ID, 1 + 10 + 4 + 1 + 10 + 1);
    scq_skip(&c, 3);
    scq_skip(&c, 1);                            /* button */
    scq_at(&c, SL_CYCLE, 1);
    scq_at(&c, SL_SOUND_MODES, 6);
    scq_skip(&c, 1);
    scq_at(&c, SL_AUTO_PLAY, 1);
    scq_skip(&c, 4);
    scq_at(&c, SL_LDAC, 1);
    scq_at(&c, SL_DUAL_CONN, 1);
    scq_skip(&c, 2);
    scq_at(&c, SL_APO, 2);
    scq_at(&c, SL_LIMIT, 2);
    scq_at(&c, SL_X5, 1);
    scq_at(&c, SL_VOICE_PROMPT, 1);             /* AmbientSoundModeVoicePrompt */
    scq_at(&c, SL_LOW_BATTERY, 1);              /* BatteryAlert */
    return done(&c);
}
EQ_COMMON(a3035_eq, 1, 10, a3035_equalizer_settings, eq_a3035, 0);
static uint8_t clamp15(unsigned v) { return (uint8_t)(v < 1 ? 1 : v > 5 ? 5 : v); }
/* a3035 / a3062 SoundModes: the strengths are kept within 1..5 (AdaptiveNoiseCanceling::new...) */
static void clamp_strengths(uint8_t *b)
{
    b[1] = (uint8_t)((clamp15(b[1] >> 4) << 4) | clamp15(b[1] & 0x0f));
    b[5] = clamp15(b[5]);
}
static void fix_a3035(uint8_t *b) { b[2] = b[0]; clamp_strengths(b); }
static const scq_migration_t a3035_mig = { 6, {
    { 0, 0, 8, -1, 0 },                 /* ambient */
    { 3, 0, 8, 0, AMB_NC },             /* noise canceling mode */
    { 1, 0, 4, 1, B(1) },               /* adaptive */
    { 1, 4, 4, 1, B(0) },               /* custom noise canceling */
    { 5, 0, 8, 0, AMB_T },              /* custom transparency */
    { 4, 0, 8, 0, AMB_NC | AMB_T },     /* wind noise reduction */
}, fix_a3035 };
enum { A3035_AMB, A3035_NC };
static const scq_setting_t a3035_settings[] = {
    SM_AMBIENT,
    SEL("NoiseCancelingMode", "Noise canceling", CAT_SOUND, SL_SOUND_MODES, 3, O_NC_CUSTOM_ADAPTIVE, IF(A3035_AMB, AMB_NC)),
    SM_ADAPTIVE_RATIO(1),
    SM_MANUAL_1_5(1, 4, 4, IF(A3035_AMB, AMB_NC), IF(A3035_NC, B(0))),
    TOG("WindNoiseSuppression", "Wind reduction", CAT_SOUND, SL_SOUND_MODES, 4, IF(A3035_AMB, AMB_NC | AMB_T)),
    RNG("ManualTransparency", "Transparency", CAT_SOUND, SL_SOUND_MODES, 5, 0, 8, ENC_DIRECT, 1, 5, 1, IF(A3035_AMB, AMB_T)),
    S_EQ, S_CYCLE, S_LIMIT, F_DUAL_CONN, F_LDAC, S_APO(O_APO_HALF_HOUR), F_AUTO_PLAY, F_LOW_BATTERY, F_VOICE_PROMPT,
    S_BATT_LEVEL(5, 0), S_FW,
};
static const scq_group_t a3035_groups[] = {
    G_SOUND_MODES_STEPS, G_EQ, G_CYCLE, G_LIMIT, G_DUAL_CONN, G_LDAC, G_APO, G_AUTO_PLAY,
    { SL_LOW_BATTERY, 1, 0x01, 0xaf, 0 }, { SL_VOICE_PROMPT, 1, 0x01, 0xae, 0 },
};
static const scq_model_t m_a3035 = { "A3035", "Soundcore Space One", 0, a3035_layout,
    a3035_settings, N(a3035_settings), a3035_groups, N(a3035_groups), &a3035_eq, 6, &a3035_mig };

/* ============================================================================================== */
/* A3040 Soundcore Space Q45                                                                      */
extern const scq_preset_t scq_presets_a3040_equalizer_settings[];
extern const unsigned scq_presets_a3040_equalizer_settings_count;
static int a3040_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_BATT, 1);
    scq_skip(&c, 1);
    scq_at(&c, SL_FW, 5);
    scq_at(&c, SL_SERIAL, 16);
    scq_at(&c, SL_EQ, EQ_BYTES(1, 10));
    scq_skip(&c, 10 + 2 + 1);                   /* DRC, unknown, button */
    scq_at(&c, SL_CYCLE, 1);
    scq_at(&c, SL_SOUND_MODES, 6);
    scq_skip(&c, 6);
    scq_at(&c, SL_LDAC, 1);
    scq_at(&c, SL_DUAL_CONN, 1);
    scq_skip(&c, 2);
    scq_at(&c, SL_APO, 2);
    scq_at(&c, SL_LIMIT, 2);
    scq_at(&c, SL_X5, 1);
    scq_at(&c, SL_VOICE_PROMPT, 1);
    scq_at(&c, SL_LOW_BATTERY, 1);
    scq_skip(&c, 5);
    scq_at(&c, SL_HEAR_ID, 1 + 20 + 4 + 1 + 20 + 10 + 2);
    return done(&c);
}
EQ_COMMON(a3040_eq, 1, 10, a3040_equalizer_settings, eq_a3040, 0);
static const scq_migration_t a3040_mig = { 7, {
    { 0, 0, 8, -1, 0 },                 /* ambient */
    { 3, 0, 8, 0, AMB_NC },             /* noise canceling mode */
    { 1, 4, 4, 1, B(0) },               /* manual */
    { 1, 0, 4, 1, B(1) },               /* adaptive */
    { 2, 0, 8, 0, AMB_T },              /* transparency mode */
    { 5, 0, 8, 4, B(1) },               /* manual transparency */
    { 4, 0, 8, 0, AMB_NC | AMB_T },     /* wind noise reduction */
}, 0 };
enum { A3040_AMB, A3040_TR, A3040_NC };
static const scq_setting_t a3040_settings[] = {
    SM_AMBIENT,
    SEL("TransparencyMode", "Transparency", CAT_SOUND, SL_SOUND_MODES, 2, O_TRANSPARENCY_A3040, IF(A3040_AMB, AMB_T)),
    SEL("NoiseCancelingMode", "Noise canceling", CAT_SOUND, SL_SOUND_MODES, 3, O_NC_MANUAL_ADAPTIVE, IF(A3040_AMB, AMB_NC)),
    SM_MANUAL_1_5(1, 4, 4, IF(A3040_AMB, AMB_NC), IF(A3040_NC, B(0))),
    TOG("WindNoiseSuppression", "Wind reduction", CAT_SOUND, SL_SOUND_MODES, 4, IF(A3040_AMB, AMB_NC | AMB_T)),
    RNG("ManualTransparency", "Transp. level", CAT_SOUND, SL_SOUND_MODES, 5, 0, 8, ENC_DIRECT, 1, 5, 1,
        IF(A3040_AMB, AMB_T), IF(A3040_TR, B(1))),
    S_EQ, S_CYCLE, F_DUAL_CONN, F_LDAC, F_VOICE_PROMPT, F_LOW_BATTERY, S_APO(O_APO_HALF_HOUR), S_LIMIT,
    S_BATT_LEVEL(5, 0), S_FW,
};
static const scq_group_t a3040_groups[] = {
    G_SOUND_MODES_STEPS, G_EQ, G_CYCLE, G_DUAL_CONN, G_LDAC,
    { SL_VOICE_PROMPT, 1, 0x01, 0xae, 0 }, { SL_LOW_BATTERY, 1, 0x01, 0xaf, 0 }, G_APO, G_LIMIT,
};
static const scq_model_t m_a3040 = { "A3040", "Soundcore Space Q45", 0, a3040_layout,
    a3040_settings, N(a3040_settings), a3040_groups, N(a3040_groups), &a3040_eq, 6, &a3040_mig };

/* ============================================================================================== */
/* A3062 Soundcore Space One Pro                                                                  */
extern const scq_preset_t scq_presets_a3062_equalizer_settings[];
extern const unsigned scq_presets_a3062_equalizer_settings_count;
static int a3062_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_BATT, 2);
    scq_at(&c, SL_FW, 5);
    scq_at(&c, SL_SERIAL, 16);
    scq_at(&c, SL_EQ, EQ_BYTES(1, 10));
    scq_skip(&c, 2);
    scq_at(&c, SL_HEAR_ID, CUSTOM_HEAR_ID_END(1, 10));
    scq_skip(&c, 2 + 1);
    scq_at(&c, SL_CYCLE, 1);
    scq_at(&c, SL_SOUND_MODES, 6);
    scq_skip(&c, 1);
    scq_at(&c, SL_LOW_BATTERY, 1);
    scq_at(&c, SL_X0, 1);                       /* Dolby audio */
    scq_at(&c, SL_LDAC, 1);
    scq_at(&c, SL_DUAL_CONN, 1);
    scq_at(&c, SL_APO, 2);
    scq_at(&c, SL_LIMIT, 2);
    scq_at(&c, SL_X5, 1);
    scq_at(&c, SL_X1, 1);                       /* side tone */
    scq_at(&c, SL_VOICE_PROMPT, 1);
    return done(&c);
}
EQ_COMMON(a3062_eq, 1, 10, a3062_equalizer_settings, eq_a3062, 0);
static void fix_a3062(uint8_t *b) { b[2] = 1; clamp_strengths(b); }
static const scq_migration_t a3062_mig = { 6, {
    { 0, 0, 8, -1, 0 }, { 3, 0, 8, 0, AMB_NC }, { 1, 0, 4, 1, B(1) }, { 1, 4, 4, 1, B(0) },
    { 5, 0, 8, 0, AMB_T }, { 4, 0, 8, 0, AMB_NC | AMB_T },
}, fix_a3062 };
static const scq_setting_t a3062_settings[] = {
    SM_AMBIENT,
    SEL("NoiseCancelingMode", "Noise canceling", CAT_SOUND, SL_SOUND_MODES, 3, O_NC_CUSTOM_ADAPTIVE, IF(A3035_AMB, AMB_NC)),
    SM_ADAPTIVE_RATIO(1),
    SM_MANUAL_1_5(1, 4, 4, IF(A3035_AMB, AMB_NC), IF(A3035_NC, B(0))),
    TOG("WindNoiseSuppression", "Wind reduction", CAT_SOUND, SL_SOUND_MODES, 4, IF(A3035_AMB, AMB_NC | AMB_T)),
    RNG("ManualTransparency", "Transparency", CAT_SOUND, SL_SOUND_MODES, 5, 0, 8, ENC_DIRECT, 1, 5, 1, IF(A3035_AMB, AMB_T)),
    S_EQ, S_CYCLE, S_LIMIT, F_DUAL_CONN, F_LDAC, S_APO(O_APO_HALF_HOUR),
    TOG("DolbyAudio", "Dolby audio", CAT_GENERAL, SL_X0, 0),
    F_LOW_BATTERY,
    TOG("SideTone", "Side tone", CAT_GENERAL, SL_X1, 0),
    F_VOICE_PROMPT,
    S_BATT_SINGLE(10, 1), S_FW,
};
static const scq_group_t a3062_groups[] = {
    G_SOUND_MODES_STEPS, G_EQ, G_CYCLE, G_LIMIT, G_DUAL_CONN, G_LDAC, G_APO, { SL_X0, 1, 0x02, 0x86, 0 },
    G_LOW_BATTERY, { SL_X1, 1, 0x01, 0x84, 0 }, { SL_VOICE_PROMPT, 1, 0x01, 0xae, 0 },
};
static const scq_model_t m_a3062 = { "A3062", "Soundcore Space One Pro", 0, a3062_layout,
    a3062_settings, N(a3062_settings), a3062_groups, N(a3062_groups), &a3062_eq, 6, &a3062_mig };

/* ============================================================================================== */
/* A3116 Soundcore Motion+ (speaker; packets without checksum)                                    */
/* charging, level, volume, unknown, auto power off, FirmwareVersion, SerialNumber, preset (1 byte),
 * 9 bands (-6..6)                                                                                 */
extern const scq_preset_t scq_presets_a3116_module_settings[];
extern const unsigned scq_presets_a3116_module_settings_count;
static const uint16_t k_hz_a3116[9] = { 80, 150, 300, 600, 1200, 2500, 5000, 10000, 16000 };
static int a3116_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_X0, 2);                       /* charging, level */
    scq_at(&c, SL_X1, 1);                       /* volume */
    scq_skip(&c, 1);
    scq_at(&c, SL_X2, 1);                       /* auto power off */
    scq_at(&c, SL_FW, 5);
    scq_at(&c, SL_SERIAL, 16);
    scq_at(&c, SL_EQ, 1 + 9);
    local(&c, SL_VOICE_PROMPT, 0, 1);
    return done(&c);
}
static unsigned a3116_eq_build(const scq_dev_t *d, const uint8_t *st, uint8_t *out, unsigned cap)
{
    const uint8_t *cur = scq_slot(d, d->st, SL_EQ), *want = scq_slot(d, st, SL_EQ);
    unsigned n = 0;
    if (cur[0] != want[0]) n += scq_emit(out + n, cap - n, d, 0x02, 0x81, want, 1);
    if (!same_bytes(cur + 1, want + 1, 9)) n += scq_emit(out + n, cap - n, d, 0x02, 0x83, want + 1, 9);
    return n;
}
static const scq_eq_t a3116_eq = {
    .channels = 1, .bands = 9, .visible = 9, .fraction = 0, .min = -6, .max = 6, .edit_min = -6,
    .edit_max = 6, .custom_id = 0xf, .preset_id_bytes = 1, .presets = scq_presets_a3116_module_settings,
    .n_presets = &scq_presets_a3116_module_settings_count, .band_hz = k_hz_a3116, .build = a3116_eq_build,
};
static const scq_setting_t a3116_settings[] = {
    S_EQ,
    RNG("Volume", "Volume", CAT_GENERAL, SL_X1, 0, 0, 8, ENC_DIRECT, 0, 16, 1),
    F_VOICE_PROMPT,
    SEL("AutoPowerOff", "Auto power off", CAT_GENERAL, SL_X2, 0, O_A3116_APO),
    INFO("BatteryLevel", "Battery", SL_X0, 1, INFO_LEVEL, .min = 5, .max = 0),
    INFO("IsCharging", "Charging", SL_X0, 0, INFO_YESNO),
    S_FW,
};
static const scq_group_t a3116_groups[] = {
    G_EQ, { SL_X1, 1, 0x01, 0x81, 0 }, G_VOICE_PROMPT, { SL_X2, 1, 0x01, 0x83, 0 },
};
static const scq_model_t m_a3116 = { "A3116", "Soundcore Motion+", MF_NO_CHECKSUM | MF_ASK_VOICE, a3116_layout,
    a3116_settings, N(a3116_settings), a3116_groups, N(a3116_groups), &a3116_eq, 0, 0 };

/* ============================================================================================== */
/* A3330 Soundcore C30i                                                                           */
extern const scq_preset_t scq_presets_a3330_equalizer_settings[];
extern const unsigned scq_presets_a3330_equalizer_settings_count;
static int a3330_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_LEVELS, 2);
    scq_at(&c, SL_FW_DUAL, 10);
    scq_at(&c, SL_SERIAL, 16);
    scq_skip(&c, 5);
    scq_at(&c, SL_CASE, 1);
    scq_skip(&c, 1 + 6 + 1 + 1);                /* unknown, buttons, unknown, surround sound */
    scq_at(&c, SL_TOUCH_TONE, 1);
    scq_at(&c, SL_LOW_BATTERY, 1);
    scq_at(&c, SL_DUAL_CONN, 1);
    scq_at(&c, SL_BUTTONS_OFF, 1);
    scq_skip(&c, 1);
    scq_at(&c, SL_EQ, EQ_BYTES(1, 10));
    return done(&c);
}
EQ_COMMON(a3330_eq, 1, 10, a3330_equalizer_settings, eq_drc, 0);
static const scq_setting_t a3330_settings[] = {
    S_EQ, F_BUTTONS, F_DUAL_CONN, F_TOUCH_TONE, F_LOW_BATTERY, S_TWS, S_BATT_LEVELS(5, 0), S_CASE(5, 0), S_FW_DUAL,
};
static const scq_group_t a3330_groups[] = { G_EQ, G_BUTTONS, G_DUAL_CONN, G_TOUCH_TONE, G_LOW_BATTERY };
static const scq_model_t m_a3330 = { "A3330", "Soundcore C30i", 0, a3330_layout,
    a3330_settings, N(a3330_settings), a3330_groups, N(a3330_groups), &a3330_eq, 0, 0 };

/* ============================================================================================== */
/* A3388 Soundcore AeroClip: one channel in the state, sent as two (02 83)                         */
static int a3388_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_LEVELS, 2);
    scq_at(&c, SL_FW_DUAL, 10);
    scq_at(&c, SL_SERIAL, 16);
    scq_skip(&c, 5);
    scq_at(&c, SL_CASE, 1);
    scq_skip(&c, 1 + 4 + 2 + 1 + 1);
    scq_at(&c, SL_TOUCH_TONE, 1);
    scq_at(&c, SL_LOW_BATTERY, 1);
    scq_at(&c, SL_DUAL_CONN, 1);
    scq_at(&c, SL_BUTTONS_OFF, 1);
    scq_skip(&c, 1);
    scq_at(&c, SL_EQ, EQ_BYTES(1, 10));
    return done(&c);
}
static unsigned a3388_eq_build(const scq_dev_t *d, const uint8_t *st, uint8_t *out, unsigned cap)
{
    uint8_t b[24];
    unsigned n = 0;
    b[n++] = eq_at(d, st)[0];
    b[n++] = eq_at(d, st)[1];
    n += scq_put_eq_bands(d, st, b + n, 0);
    n += scq_put_eq_bands(d, st, b + n, 0);
    return scq_emit(out, cap, d, 0x02, 0x83, b, n);
}
EQ_COMMON(a3388_eq, 1, 10, common_settings_type_2, a3388_eq_build, 0);
static const scq_setting_t a3388_settings[] = {
    S_EQ, F_BUTTONS, F_DUAL_CONN, F_TOUCH_TONE, F_LOW_BATTERY, S_TWS, S_BATT_LEVELS(10, 1), S_CASE(10, 1), S_FW_DUAL,
};
static const scq_model_t m_a3388 = { "A3388", "Soundcore AeroClip", 0, a3388_layout,
    a3388_settings, N(a3388_settings), a3330_groups, N(a3330_groups), &a3388_eq, 0, 0 };

/* ============================================================================================== */
/* A3876 Soundcore V20i                                                                           */
extern const scq_preset_t scq_presets_a3876_equalizer_settings[];
extern const unsigned scq_presets_a3876_equalizer_settings_count;
static int a3876_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_LEVELS, 2);
    scq_at(&c, SL_FW_DUAL, 10);
    scq_at(&c, SL_SERIAL, 16);
    scq_skip(&c, 6);
    scq_at(&c, SL_EQ, EQ_BYTES(2, 10));
    scq_skip(&c, 1 + 8 + 7 + 1);                /* unknown, buttons, lights, unknown */
    scq_at(&c, SL_VOICE_PROMPT, 1);
    scq_at(&c, SL_APO, 2);
    scq_skip(&c, 1);
    scq_at(&c, SL_GAMING_MODE, 1);
    scq_skip(&c, 1);                            /* volume balance */
    scq_at(&c, SL_DUAL_CONN, 1);
    return done(&c);
}
/* a3876 set_equalizer_with_drc: preset, channel 1, channel 1 through the DRC */
static unsigned a3876_eq_build(const scq_dev_t *d, const uint8_t *st, uint8_t *out, unsigned cap)
{
    uint8_t b[24], t[40];
    unsigned n = 0;
    b[n++] = eq_at(d, st)[0];
    b[n++] = eq_at(d, st)[1];
    scq_put_eq_bands(d, st, t, 0);
    for (unsigned i = 0; i < 10; i++) b[n++] = t[i];
    scq_put_eq_bands(d, st, t, 1);
    for (unsigned i = 0; i < 10; i++) b[n++] = t[i];
    return scq_emit(out, cap, d, 0x02, 0x83, b, n);
}
EQ_COMMON(a3876_eq, 2, 10, a3876_equalizer_settings, a3876_eq_build, 0);
static const scq_setting_t a3876_settings[] = {
    S_EQ, F_DUAL_CONN, S_APO(O_APO_10_60), F_VOICE_PROMPT, F_GAMING, S_TWS, S_BATT_LEVELS(10, 1), S_FW_DUAL,
};
static const scq_group_t a3876_groups[] = { G_EQ, G_DUAL_CONN, G_APO, G_VOICE_PROMPT, G_GAMING };
static const scq_model_t m_a3876 = { "A3876", "Soundcore V20i", 0, a3876_layout,
    a3876_settings, N(a3876_settings), a3876_groups, N(a3876_groups), &a3876_eq, 0, 0 };

/* ============================================================================================== */
/* A3909 Soundcore Liberty 2 Pro: battery and versions only (its equalizer state is a preset id)  */
static int a3909_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_skip(&c, 2 + 1 + 1 + 1 + 16 + 4 + 4);
    local(&c, SL_FW_DUAL, 0, 10);
    local(&c, SL_SERIAL, 10, 16);
    return done(&c);
}
static const scq_setting_t a3909_settings[] = { S_TWS, S_BATT_DUAL(5, 0), S_FW_DUAL };
static const scq_model_t m_a3909 = { "A3909", "Soundcore Liberty 2 Pro", MF_ASK_SERIAL, a3909_layout,
    a3909_settings, N(a3909_settings), 0, 0, 0, 0, 0 };

/* ============================================================================================== */
/* A3926 Soundcore Life Dot 2S                                                                    */
static int a3926_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_at(&c, SL_EQ, EQ_BYTES(2, 8));
    scq_at(&c, SL_GENDER, 1);
    scq_at(&c, SL_AGE, 1);
    scq_at(&c, SL_HEAR_ID, BASIC_HEAR_ID);
    scq_skip(&c, COMMON_BUTTONS);
    local(&c, SL_FW_DUAL, 0, 10);
    local(&c, SL_SERIAL, 10, 16);
    return done(&c);
}
EQ_COMMON(a3926_eq, 2, 8, common_settings, eq_hid_basic, 1);
static const scq_setting_t a3926_settings[] = { S_EQ, S_TWS, S_BATT_DUAL(5, 0), S_FW_DUAL };
static const scq_group_t eq_only_groups[] = { G_EQ };
static const scq_model_t m_a3926 = { "A3926", "Soundcore Life Dot 2S", MF_ASK_SERIAL, a3926_layout,
    a3926_settings, N(a3926_settings), eq_only_groups, N(eq_only_groups), &a3926_eq, 0, 0 };

/* ============================================================================================== */
/* A3930 Soundcore Liberty 2 Pro+                                                                 */
static int a3930_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_at(&c, SL_EQ, EQ_BYTES(2, 8));
    scq_at(&c, SL_GENDER, 1);
    scq_at(&c, SL_AGE, 1);
    scq_at(&c, SL_HEAR_ID, CUSTOM_HEAR_ID(2, 8));
    scq_skip(&c, COMMON_BUTTONS);
    scq_at(&c, SL_SOUND_MODES, 4);
    local(&c, SL_FW_DUAL, 0, 10);
    local(&c, SL_SERIAL, 10, 16);
    return done(&c);
}
EQ_COMMON(a3930_eq, 2, 8, common_settings, eq_hid_take, 1);
static const scq_setting_t a3930_settings[] = { SM1_AMBIENT(O_AMBIENT_NT), S_EQ, S_TWS, S_BATT_DUAL(5, 0), S_FW_DUAL };
static const scq_group_t a3930_groups[] = { G_SOUND_MODES_V1, G_EQ };
static const scq_model_t m_a3930 = { "A3930", "Soundcore Liberty 2 Pro+", MF_ASK_SERIAL, a3930_layout,
    a3930_settings, N(a3930_settings), a3930_groups, N(a3930_groups), &a3930_eq, 4, 0 };

/* ============================================================================================== */
/* A3931 Soundcore Life Dot 2 NC (and A3935 Life A2 NC)                                           */
static int a3931_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_at(&c, SL_EQ, EQ_BYTES(2, 8));
    scq_skip(&c, COMMON_BUTTONS);
    scq_at(&c, SL_SOUND_MODES, 4);
    scq_skip(&c, 1);
    scq_at(&c, SL_TOUCH_TONE, 1);
    scq_at(&c, SL_APO, 2);
    local(&c, SL_FW_DUAL, 0, 10);
    local(&c, SL_SERIAL, 10, 16);
    return done(&c);
}
EQ_COMMON(a3931_eq, 2, 8, common_settings, eq_drc, 1);
enum { A3931_AMB };
static const scq_setting_t a3931_settings[] = {
    SM1_AMBIENT(O_AMBIENT),
    SEL("TransparencyMode", "Transparency", CAT_SOUND, SL_SOUND_MODES, 2, O_TRANSPARENCY, IF(A3931_AMB, AMB_T)),
    SEL("NoiseCancelingMode", "Noise canceling", CAT_SOUND, SL_SOUND_MODES, 1, O_NC_SCENE, IF(A3931_AMB, AMB_NC)),
    S_EQ, S_APO(O_APO_ALL), F_TOUCH_TONE, S_TWS, S_BATT_DUAL(5, 0), S_FW_DUAL,
};
static const scq_group_t a3931_groups[] = { G_SOUND_MODES_V1, G_EQ, G_APO, G_TOUCH_TONE };
static const scq_model_t m_a3931 = { "A3931", "Soundcore Life Dot 2 NC", MF_ASK_SERIAL, a3931_layout,
    a3931_settings, N(a3931_settings), a3931_groups, N(a3931_groups), &a3931_eq, 4, 0 };
static const scq_model_t m_a3935 = { "A3935", "Soundcore Life A2 NC", MF_ASK_SERIAL, a3931_layout,
    a3931_settings, N(a3931_settings), a3931_groups, N(a3931_groups), &a3931_eq, 4, 0 };

/* ============================================================================================== */
/* A3933 Soundcore Life Note 3 (and A3939 Life P3)                                                */
static int a3933_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_at(&c, SL_FW_DUAL, 10);
    scq_at(&c, SL_SERIAL, 16);
    scq_at(&c, SL_EQ, EQ_BYTES(2, 10));
    scq_at(&c, SL_AGE, 1);
    if (!c.ok || b[c.pos - 1] == 0xff) scq_skip(&c, 48);     /* no hear id support: 48 unknown bytes */
    else scq_at(&c, SL_HEAR_ID, CUSTOM_HEAR_ID_END(2, 10));
    scq_skip(&c, COMMON_BUTTONS);
    scq_at(&c, SL_CYCLE, 1);
    scq_at(&c, SL_SOUND_MODES, 4);
    scq_skip(&c, 2);
    if (!c.ok) return 0;
    if (scq_left(&c) >= 4 + 3 + 3) {
        scq_at(&c, SL_TOUCH_TONE, 1);
        scq_at(&c, SL_WEARING_DETECTION, 1);
        scq_at(&c, SL_GAMING_MODE, 1);
        scq_at(&c, SL_CASE, 1);
    }
    return 1;
}
EQ_COMMON(a3933_eq, 2, 10, common_settings, eq_plain, 1);
static const scq_opt_t O_NC_TIO[] = {
    { "Transport", "Transport", 0 }, { "Indoor", "Indoor", 2 }, { "Outdoor", "Outdoor", 1 },
};
static const scq_setting_t a3933_settings[] = {
    SM1_AMBIENT(O_AMBIENT),
    SEL("TransparencyMode", "Transparency", CAT_SOUND, SL_SOUND_MODES, 2, O_TRANSPARENCY, IF(A3931_AMB, AMB_T)),
    SEL("NoiseCancelingMode", "Noise canceling", CAT_SOUND, SL_SOUND_MODES, 1, O_NC_TIO, IF(A3931_AMB, AMB_NC)),
    S_EQ, S_CYCLE, F_TOUCH_TONE, F_GAMING, F_WEARING_DET, S_TWS, S_BATT_DUAL(5, 0), S_CASE(5, 0), S_FW_DUAL,
};
static const scq_group_t a3933_groups[] = {
    G_SOUND_MODES_V1, G_EQ, G_CYCLE, G_TOUCH_TONE, G_GAMING, G_WEARING_DET,
};
static const scq_model_t m_a3933 = { "A3933", "Soundcore Life Note 3", 0, a3933_layout,
    a3933_settings, N(a3933_settings), a3933_groups, N(a3933_groups), &a3933_eq, 4, 0 };
static const scq_model_t m_a3939 = { "A3939", "Soundcore Life P3", 0, a3933_layout,
    a3933_settings, N(a3933_settings), a3933_groups, N(a3933_groups), &a3933_eq, 4, 0 };

/* ============================================================================================== */
/* A3936 Soundcore Space A40                                                                      */
static int a3936_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_at(&c, SL_FW_DUAL, 10);
    scq_at(&c, SL_SERIAL, 16);
    scq_at(&c, SL_EQ, EQ_BYTES(2, 10));
    scq_at(&c, SL_AGE, 1);
    scq_at(&c, SL_HEAR_ID, CUSTOM_HEAR_ID_END(2, 10));
    scq_skip(&c, 1 + COMMON_BUTTONS);
    scq_at(&c, SL_CYCLE, 1);
    scq_at(&c, SL_SOUND_MODES, 6);
    scq_at(&c, SL_TOUCH_TONE, 1);
    scq_at(&c, SL_CASE, 1);
    scq_skip(&c, 1);
    scq_at(&c, SL_LDAC, 1);
    scq_at(&c, SL_DUAL_CONN, 1);
    scq_at(&c, SL_APO, 2);
    scq_at(&c, SL_GAMING_MODE, 1);
    return done(&c);
}
EQ_COMMON(a3936_eq, 2, 10, common_settings_type_2, eq_hid_end_forced, 1);
enum { A3936_AMB, A3936_TR, A3936_NC };
static const scq_setting_t a3936_settings[] = {
    SM_AMBIENT,
    SEL("TransparencyMode", "Transparency", CAT_SOUND, SL_SOUND_MODES, 2, O_TRANSPARENCY, IF(A3936_AMB, AMB_T)),
    SEL("NoiseCancelingMode", "Noise canceling", CAT_SOUND, SL_SOUND_MODES, 3, O_NC_MANUAL_ADAPTIVE, IF(A3936_AMB, AMB_NC)),
    SM_ADAPTIVE_NAMED(1, O_ADAPTIVE_NOISE_LEVEL),
    SELB("ManualNoiseCanceling", "Strength", CAT_SOUND, SL_SOUND_MODES, 1, 4, 4, O_MANUAL_NAMED,
         IF(A3936_AMB, AMB_NC), IF(A3936_NC, B(0))),
    SM_WIND(4, IF(A3936_AMB, AMB_NC | AMB_T)), SM_WIND_DETECTED(4),
    S_EQ, S_CYCLE, F_DUAL_CONN, S_APO(O_APO_HALF_HOUR), F_LDAC, F_TOUCH_TONE, F_GAMING,
    S_TWS, S_BATT_DUAL(5, 0), S_CASE(10, 0), S_FW_DUAL,
};
static const scq_group_t a3936_groups[] = {
    G_SOUND_MODES, G_EQ, G_CYCLE, G_DUAL_CONN, G_APO, G_LDAC, G_TOUCH_TONE, G_GAMING,
};
static const scq_model_t m_a3936 = { "A3936", "Soundcore Space A40", 0, a3936_layout,
    a3936_settings, N(a3936_settings), a3936_groups, N(a3936_groups), &a3936_eq, 6, 0 };

/* ============================================================================================== */
/* A3944 Soundcore Life P2 Mini                                                                   */
extern const scq_preset_t scq_presets_a3944_equalizer_settings[];
extern const unsigned scq_presets_a3944_equalizer_settings_count;
static int a3944_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_at(&c, SL_FW_DUAL, 10);
    scq_at(&c, SL_SERIAL, 16);
    scq_at(&c, SL_EQ, EQ_BYTES(1, 10));
    scq_skip(&c, 11 + COMMON_BUTTONS + 5);
    scq_at(&c, SL_TOUCH_TONE, 1);
    return done(&c);
}
EQ_COMMON(a3944_eq, 1, 10, a3944_equalizer_settings, eq_drc, 0);
static const scq_setting_t a3944_settings[] = { S_EQ, F_TOUCH_TONE, S_BATT_DUAL(5, 0), S_FW_DUAL };
static const scq_group_t eq_touch_groups[] = { G_EQ, G_TOUCH_TONE };
static const scq_model_t m_a3944 = { "A3944", "Soundcore Life P2 Mini", 0, a3944_layout,
    a3944_settings, N(a3944_settings), eq_touch_groups, N(eq_touch_groups), &a3944_eq, 0, 0 };

/* ============================================================================================== */
/* A3945 Soundcore Life Note 3S                                                                   */
static int a3945_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_at(&c, SL_FW_DUAL, 10);
    scq_at(&c, SL_SERIAL, 16);
    scq_at(&c, SL_EQ, EQ_BYTES(2, 10));
    scq_skip(&c, COMMON_BUTTONS);
    scq_at(&c, SL_TOUCH_TONE, 1);
    scq_at(&c, SL_WEARING_DETECTION, 1);
    scq_at(&c, SL_GAMING_MODE, 1);
    scq_at(&c, SL_CASE, 1);
    return done(&c);
}
EQ_COMMON(a3945_eq, 2, 10, common_settings, eq_plain, 1);
static const scq_setting_t a3945_settings[] = {
    S_EQ, F_TOUCH_TONE, F_GAMING, F_WEARING_DET, S_TWS, S_BATT_DUAL(5, 0), S_CASE(5, 0), S_FW_DUAL,
};
static const scq_group_t a3945_groups[] = { G_EQ, G_TOUCH_TONE, G_GAMING, G_WEARING_DET };
static const scq_model_t m_a3945 = { "A3945", "Soundcore Life Note 3S", 0, a3945_layout,
    a3945_settings, N(a3945_settings), a3945_groups, N(a3945_groups), &a3945_eq, 0, 0 };

/* ============================================================================================== */
/* A3947 Soundcore Liberty 4 NC                                                                   */
static int a3947_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_at(&c, SL_FW_DUAL, 10);
    scq_at(&c, SL_SERIAL, 16);
    scq_skip(&c, 5);
    scq_at(&c, SL_EQ, EQ_BYTES(2, 10));
    scq_skip(&c, 1);
    scq_at(&c, SL_HEAR_ID, 1 + 20 + 4 + 1 + 20 + 1);
    scq_skip(&c, 2 + 16);                       /* OpenSCQ30 reads 1 + 16; its test packet puts the cycle here */
    scq_at(&c, SL_CYCLE, 1);
    scq_at(&c, SL_SOUND_MODES, 7);
    scq_skip(&c, 6);
    scq_at(&c, SL_CASE, 1);
    scq_skip(&c, 1);
    scq_at(&c, SL_SOUND_LEAK, 1);
    scq_skip(&c, 1);
    scq_at(&c, SL_GAMING_MODE, 1);
    scq_at(&c, SL_TOUCH_TONE, 1);
    scq_skip(&c, 2);
    scq_at(&c, SL_DUAL_CONN, 1);
    scq_at(&c, SL_SURROUND, 1);
    scq_at(&c, SL_LIMIT, 2);
    scq_at(&c, SL_X5, 1);
    scq_at(&c, SL_AUTO_PLAY, 1);
    scq_at(&c, SL_WEARING_TONE, 1);
    scq_at(&c, SL_APO, 2);
    scq_at(&c, SL_TOUCH_LOCK, 1);
    scq_at(&c, SL_LOW_BATTERY, 1);
    local(&c, SL_LDAC, 0, 1);
    return done(&c);
}
EQ_COMMON(a3947_eq, 2, 10, common_settings, eq_a3947, 0);
static const scq_migration_t a3947_mig = { 8, {
    { 0, 0, 8, -1, 0 },                 /* ambient */
    { 2, 0, 8, 0, AMB_T },              /* transparency mode */
    { 3, 0, 8, 0, AMB_NC },             /* noise canceling mode */
    { 6, 0, 8, 2, B(2) },               /* transportation mode */
    { 1, 4, 4, 2, B(0) },               /* manual */
    { 1, 0, 4, 2, B(1) },               /* adaptive */
    { 5, 0, 8, 2, B(1) },               /* environment detection */
    { 4, 0, 8, 0, AMB_NC | AMB_T },     /* wind noise */
}, 0 };
enum { A3947_AMB, A3947_TR, A3947_NC };
static const scq_setting_t a3947_settings[] = {
    SM_AMBIENT,
    SEL("TransparencyMode", "Transparency", CAT_SOUND, SL_SOUND_MODES, 2, O_TRANSPARENCY, IF(A3947_AMB, AMB_T)),
    SEL("NoiseCancelingMode", "Noise canceling", CAT_SOUND, SL_SOUND_MODES, 3, O_NC_A3947, IF(A3947_AMB, AMB_NC)),
    SM_ADAPTIVE_RATIO(1),
    SM_MANUAL_1_5(1, 4, 4, IF(A3947_AMB, AMB_NC), IF(A3947_NC, B(0))),
    SM_WIND(4, IF(A3947_AMB, AMB_NC | AMB_T)),
    SEL("TransportationMode", "Transport", CAT_SOUND, SL_SOUND_MODES, 6, O_TRANSPORT_A3947,
        IF(A3947_AMB, AMB_NC), IF(A3947_NC, B(2))),
    TOG("EnvironmentDetection", "Environment detection", CAT_SOUND, SL_SOUND_MODES, 5,
        IF(A3947_AMB, AMB_NC), IF(A3947_NC, B(1))),
    S_EQ, S_CYCLE, S_LIMIT, F_LDAC, F_TOUCH_TONE, F_GAMING, F_SOUND_LEAK, F_SURROUND, F_AUTO_PLAY,
    F_WEARING_TONE, F_TOUCH_LOCK, F_LOW_BATTERY, S_APO(O_APO_10_60),
    S_FW_DUAL, S_TWS, S_BATT_DUAL(5, 0), S_CASE(5, 0),
};
static const scq_group_t a3947_groups[] = {
    G_SOUND_MODES_STEPS, G_EQ, G_CYCLE, G_LIMIT, G_LDAC, G_TOUCH_TONE, { SL_GAMING_MODE, 1, 0x10, 0x85, 0 },
    G_SOUND_LEAK, G_SURROUND, G_AUTO_PLAY, G_WEARING_TONE, G_TOUCH_LOCK, G_LOW_BATTERY, G_APO,
};
static const scq_model_t m_a3947 = { "A3947", "Soundcore Liberty 4 NC", MF_ASK_LDAC, a3947_layout,
    a3947_settings, N(a3947_settings), a3947_groups, N(a3947_groups), &a3947_eq, 7, &a3947_mig };

/* ============================================================================================== */
/* A3948 Soundcore A20i and A3949 P20i / P25i / R50i                                               */
static int a3948_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_at(&c, SL_FW_DUAL, 10);
    scq_at(&c, SL_SERIAL, 16);
    scq_at(&c, SL_EQ, EQ_BYTES(1, 10));
    scq_skip(&c, 11 + COMMON_BUTTONS + 5);
    scq_at(&c, SL_TOUCH_TONE, 1);
    return done(&c);
}
EQ_COMMON(a3948_eq, 1, 10, common_settings_type_2, eq_drc, 1);
static const scq_setting_t a3948_settings[] = { S_EQ, F_TOUCH_TONE, S_FW_DUAL, S_TWS, S_BATT_DUAL(5, 0) };
static const scq_model_t m_a3948 = { "A3948", "Soundcore A20i", 0, a3948_layout,
    a3948_settings, N(a3948_settings), eq_touch_groups, N(eq_touch_groups), &a3948_eq, 0, 0 };

static int a3949_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_at(&c, SL_FW_DUAL, 10);
    scq_at(&c, SL_SERIAL, 16);
    scq_at(&c, SL_EQ, EQ_BYTES(1, 10));
    scq_skip(&c, 11 + COMMON_BUTTONS + 4);
    scq_at(&c, SL_GAMING_MODE, 1);
    scq_at(&c, SL_TOUCH_TONE, 1);
    return done(&c);
}
static const scq_eq_t a3949_eq = {
    .channels = 1, .bands = 10, .visible = 8, .fraction = 1, .min = -120, .max = 134, .edit_min = -60,
    .edit_max = 60, .custom_id = 0xffff, .preset_id_bytes = 2, .needs_tws = 1,
    .presets = scq_presets_common_settings_type_2, .n_presets = &scq_presets_common_settings_type_2_count,
    .band_hz = k_hz_common, .build = eq_drc,
};
static const scq_setting_t a3949_settings[] = {
    { .id = "PresetEqualizerProfile", .label = "Equalizer", .kind = SK_EQ_PRESET, .cat = CAT_EQ, .slot = SL_EQ, .bits = 8 },
    F_GAMING, F_TOUCH_TONE, S_FW_DUAL, S_TWS, S_BATT_DUAL(5, 0),
};
static const scq_group_t a3949_groups[] = { G_EQ, G_GAMING, G_TOUCH_TONE };
static const scq_model_t m_a3949 = { "A3949", "Soundcore P20i / P25i / R50i", 0, a3949_layout,
    a3949_settings, N(a3949_settings), a3949_groups, N(a3949_groups), &a3949_eq, 0, 0 };

/* ============================================================================================== */
/* A3951 Soundcore Liberty Air 2 Pro                                                              */
static int a3951_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_at(&c, SL_EQ, EQ_BYTES(2, 8));
    scq_at(&c, SL_GENDER, 1);
    scq_at(&c, SL_AGE, 1);
    scq_at(&c, SL_HEAR_ID, CUSTOM_HEAR_ID(2, 8));
    scq_skip(&c, COMMON_BUTTONS);
    scq_at(&c, SL_SOUND_MODES, 4);
    scq_skip(&c, 1);
    scq_at(&c, SL_WEARING_DETECTION, 1);
    scq_at(&c, SL_TOUCH_TONE, 1);
    local(&c, SL_FW_DUAL, 0, 10);
    local(&c, SL_SERIAL, 10, 16);
    local(&c, SL_LDAC, 26, 1);
    return done(&c);
}
EQ_COMMON(a3951_eq, 2, 8, common_settings, eq_hid_take, 1);
static const scq_setting_t a3951_settings[] = {
    SM1_AMBIENT(O_AMBIENT),
    SEL("TransparencyMode", "Transparency", CAT_SOUND, SL_SOUND_MODES, 2, O_TRANSPARENCY, IF(A3931_AMB, AMB_T)),
    SM1_NC(O_NC_SCENE_CUSTOM),
    SM1_CUSTOM_NC(2),
    S_EQ, F_LDAC, F_TOUCH_TONE, F_WEARING_DET, S_TWS, S_BATT_DUAL(5, 0), S_FW_DUAL,
};
static const scq_group_t a3951_groups[] = { G_SOUND_MODES_V1, G_EQ, G_LDAC, G_TOUCH_TONE, G_WEARING_DET };
static const scq_model_t m_a3951 = { "A3951", "Soundcore Liberty Air 2 Pro", MF_ASK_SERIAL | MF_ASK_LDAC,
    a3951_layout, a3951_settings, N(a3951_settings), a3951_groups, N(a3951_groups), &a3951_eq, 4, 0 };

/* ============================================================================================== */
/* A3952 Soundcore Liberty 3 Pro                                                                  */
extern const scq_preset_t scq_presets_a3952_equalizer_settings[];
extern const unsigned scq_presets_a3952_equalizer_settings_count;
static int a3952_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_at(&c, SL_FW_DUAL, 10);
    scq_at(&c, SL_SERIAL, 16);
    scq_at(&c, SL_EQ, EQ_BYTES(2, 10));
    scq_at(&c, SL_AGE, 1);
    scq_at(&c, SL_HEAR_ID, CUSTOM_HEAR_ID_END(2, 10));
    scq_skip(&c, 1 + COMMON_BUTTONS + 4);
    scq_at(&c, SL_CYCLE, 1);
    scq_at(&c, SL_SOUND_MODES, 6);
    scq_at(&c, SL_TOUCH_TONE, 1);
    scq_at(&c, SL_WEARING_DETECTION, 1);
    scq_skip(&c, 1);
    scq_at(&c, SL_CASE, 1);
    scq_skip(&c, 2);
    scq_at(&c, SL_LDAC, 1);
    scq_skip(&c, 2);
    scq_at(&c, SL_WEARING_TONE, 1);
    scq_skip(&c, 1);
    scq_at(&c, SL_APO, 2);
    return done(&c);
}
EQ_COMMON(a3952_eq, 2, 10, a3952_equalizer_settings, eq_hid_end, 1);
static const scq_migration_t a3952_mig = { 7, {
    { 0, 0, 8, -1, 0 }, { 2, 0, 8, 0, AMB_T }, { 3, 0, 8, 0, AMB_NC }, { 1, 4, 4, 2, B(0) },
    { 1, 0, 4, 2, B(1) }, { 4, 0, 8, 0, AMB_NC | AMB_T }, { 5, 0, 8, -1, 0 },
}, 0 };
enum { A3952_AMB, A3952_NC };
static const scq_setting_t a3952_settings[] = {
    SM_AMBIENT,
    SEL("NoiseCancelingMode", "Noise canceling", CAT_SOUND, SL_SOUND_MODES, 3, O_NC_MANUAL_ADAPTIVE, IF(A3952_AMB, AMB_NC)),
    SM_ADAPTIVE_NAMED(1, O_ADAPTIVE_NOISE_LEVEL),
    SELB("ManualNoiseCanceling", "Strength", CAT_SOUND, SL_SOUND_MODES, 1, 4, 4, O_MANUAL_NAMED,
         IF(A3952_AMB, AMB_NC), IF(A3952_NC, B(0))),
    SEL("TransparencyMode", "Transparency", CAT_SOUND, SL_SOUND_MODES, 2, O_TRANSPARENCY, IF(A3952_AMB, AMB_T)),
    SM_WIND(4, IF(A3952_AMB, AMB_NC | AMB_T)),
    S_EQ, S_CYCLE, F_LDAC, F_TOUCH_TONE, F_WEARING_DET, F_WEARING_TONE, S_APO(O_APO_HALF_HOUR),
    S_TWS, S_BATT_DUAL(5, 0), S_CASE(5, 0), S_FW_DUAL,
};
static const scq_group_t a3952_groups[] = {
    G_SOUND_MODES_STEPS, G_EQ, G_CYCLE, G_LDAC, G_TOUCH_TONE, G_WEARING_DET, G_WEARING_TONE, G_APO,
};
static const scq_model_t m_a3952 = { "A3952", "Soundcore Liberty 3 Pro", 0, a3952_layout,
    a3952_settings, N(a3952_settings), a3952_groups, N(a3952_groups), &a3952_eq, 6, &a3952_mig };

/* ============================================================================================== */
/* A3953 Soundcore Liberty 4                                                                      */
static int a3953_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_at(&c, SL_FW_DUAL, 10);
    scq_at(&c, SL_SERIAL, 16);
    scq_at(&c, SL_EQ, EQ_BYTES(2, 10));
    scq_at(&c, SL_HEAR_ID_STATE, 1);
    scq_at(&c, SL_HEAR_ID, CUSTOM_HEAR_ID_END(2, 10));
    uint8_t custom_length = scq_peek(&c, 0);
    scq_skip(&c, 1 + 8 + 4 + 4);
    scq_skip(&c, custom_length > 18 ? custom_length - 18u : 0u);
    scq_at(&c, SL_CYCLE, 1);
    scq_at(&c, SL_SOUND_MODES, 6);
    scq_skip(&c, 6);
    scq_at(&c, SL_WEARING_DETECTION, 1);
    scq_skip(&c, 2);
    scq_at(&c, SL_CASE, 1);
    scq_skip(&c, 1);
    scq_at(&c, SL_LDAC, 1);
    scq_at(&c, SL_DUAL_CONN, 1);
    scq_at(&c, SL_APO, 2);
    scq_skip(&c, 1);
    scq_at(&c, SL_WEARING_TONE, 1);
    scq_at(&c, SL_LOW_BATTERY, 1);
    scq_at(&c, SL_X0, 1);                       /* ambient sound prompt */
    scq_skip(&c, 3 + 5);
    return done(&c);
}
EQ_COMMON(a3953_eq, 2, 10, common_settings_type_2, a3955_eq_build, 0);
static void fix_a3953(uint8_t *b)
{
    unsigned manual = b[1] >> 4;
    if (manual < 1) manual = 1;
    if (manual > 6) manual = 6;
    b[1] = (uint8_t)((manual << 4) | (b[1] & 0x0f));
    if (b[2] > 2) b[2] = 2;
    b[4] &= 1;
}
static const scq_migration_t a3953_mig = { 0, { { 0 } }, fix_a3953 };
static const scq_setting_t a3953_settings[] = {
    SM_AMBIENT, SM_WIND(4, IF(0, AMB_NC | AMB_T)),
    S_CYCLE, F_WEARING_DET, F_LDAC, S_APO(O_APO_10_60), F_WEARING_TONE, F_LOW_BATTERY,
    TOG("AmbientSoundPrompt", "Mode prompt", CAT_GENERAL, SL_X0, 0),
    F_DUAL_CONN, S_EQ,
    S_FW_DUAL, S_TWS, S_BATT_DUAL(5, 0), S_CASE(5, 0),
};
static const scq_group_t a3953_groups[] = {
    G_SOUND_MODES_STEPS, G_CYCLE, G_WEARING_DET, G_LDAC, G_APO, G_WEARING_TONE, G_LOW_BATTERY,
    { SL_X0, 1, 0x10, 0x83, 0 }, G_DUAL_CONN, G_EQ,
};
static const scq_model_t m_a3953 = { "A3953", "Soundcore Liberty 4", 0, a3953_layout,
    a3953_settings, N(a3953_settings), a3953_groups, N(a3953_groups), &a3953_eq, 6, &a3953_mig };

/* ============================================================================================== */
/* A3954 Soundcore Liberty 4 Pro                                                                  */
static int a3954_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_at(&c, SL_FW_DUAL, 10);
    scq_at(&c, SL_SERIAL, 16);
    scq_skip(&c, 5);                            /* case firmware */
    scq_at(&c, SL_CASE, 1);
    scq_skip(&c, 6);                            /* case serial */
    scq_at(&c, SL_EQ, EQ_BYTES(2, 10));
    scq_skip(&c, 1);
    scq_at(&c, SL_HEAR_ID, CUSTOM_HEAR_ID_END(2, 10));
    scq_skip(&c, 1 + 8);
    scq_at(&c, SL_CYCLE, 1);
    scq_at(&c, SL_SOUND_MODES, 4);
    scq_skip(&c, 3 + 4 + 1 + 3);                /* unknown, case features, air pressure, unknown */
    scq_at(&c, SL_LOW_BATTERY, 1);
    scq_at(&c, SL_LDAC, 1);
    scq_at(&c, SL_DUAL_CONN, 1);
    scq_at(&c, SL_APO, 2);
    scq_at(&c, SL_LIMIT, 2);
    scq_at(&c, SL_X5, 1);
    scq_skip(&c, 3 + 1 + 1);                    /* spatial audio, easy chat, unknown */
    scq_at(&c, SL_SOUND_LEAK, 1);
    scq_skip(&c, 3 + 1 + 1);                    /* unknown, case language, easy chat wait time */
    scq_at(&c, SL_WEARING_DETECTION, 1);
    return done(&c);
}
EQ_COMMON(a3954_eq, 2, 10, common_settings_type_2, eq_interleave, 0);
enum { A3954_AMB, A3954_MANUAL, A3954_TRANSP };
static const scq_setting_t a3954_settings[] = {
    SEL("AmbientSoundMode", "Mode", CAT_SOUND, SL_SOUND_MODES, 0, O_AMBIENT_A3954),
    RNG("ManualNoiseCanceling", "Strength", CAT_SOUND, SL_SOUND_MODES, 1, 0, 8, ENC_6_MINUS, 1, 5, 1,
        IF(A3954_MANUAL, B(1) | B(2) | B(3) | B(4) | B(5))),
    RNG("ManualTransparency", "Transparency", CAT_SOUND, SL_SOUND_MODES, 1, 0, 8, ENC_MINUS_6, 1, 5, 1,
        IF(A3954_TRANSP, B(7) | B(8) | B(9) | B(10) | B(11))),
    SEL("AirplaneMode", "Airplane mode", CAT_SOUND, SL_SOUND_MODES, 2, O_AIRPLANE, IF(A3954_AMB, B(3))),
    SM_WIND(3, IF(A3954_AMB, AMB_NC | AMB_T)), SM_WIND_DETECTED(3),
    S_EQ, S_CYCLE, S_LIMIT, F_DUAL_CONN, F_LDAC, S_APO(O_APO_10_60), F_LOW_BATTERY, F_SOUND_LEAK, F_WEARING_DET,
    S_TWS, S_BATT_DUAL(100, 0), S_CASE(10, 1), S_FW_DUAL,
};
static const scq_group_t a3954_groups[] = {
    G_SOUND_MODES, G_EQ, G_CYCLE, G_LIMIT, G_DUAL_CONN, G_LDAC, G_APO, G_LOW_BATTERY, G_SOUND_LEAK,
    G_WEARING_DET,
};
static const scq_model_t m_a3954 = { "A3954", "Soundcore Liberty 4 Pro", 0, a3954_layout,
    a3954_settings, N(a3954_settings), a3954_groups, N(a3954_groups), &a3954_eq, 4, 0 };

/* ============================================================================================== */
/* A3957 Soundcore Liberty 5                                                                      */
static int a3957_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_at(&c, SL_FW_DUAL, 10);
    scq_at(&c, SL_SERIAL, 16);
    scq_skip(&c, 5);
    scq_at(&c, SL_CASE, 1);
    scq_at(&c, SL_EQ, EQ_BYTES(2, 10));
    scq_at(&c, SL_AGE, 1);
    scq_at(&c, SL_HEAR_ID, CUSTOM_HEAR_ID_END(2, 10));
    scq_skip(&c, 1 + 8);
    scq_at(&c, SL_CYCLE, 1);
    scq_at(&c, SL_SOUND_MODES, 7);
    scq_skip(&c, 1);
    scq_at(&c, SL_WEARING_TONE, 1);
    scq_at(&c, SL_LOW_BATTERY, 1);
    scq_at(&c, SL_LDAC, 1);
    scq_at(&c, SL_DUAL_CONN, 1);
    scq_at(&c, SL_APO, 2);
    scq_at(&c, SL_LIMIT, 2);
    scq_at(&c, SL_X5, 1);
    scq_skip(&c, 1 + 6);                        /* immersive experience, unknown */
    scq_at(&c, SL_SOUND_LEAK, 1);
    scq_at(&c, SL_WEARING_DETECTION, 1);
    scq_at(&c, SL_TOUCH_TONE, 1);
    scq_at(&c, SL_GAMING_MODE, 1);
    return done(&c);
}
EQ_COMMON(a3957_eq, 2, 10, common_settings_type_2, eq_interleave, 0);
static const scq_migration_t a3957_mig = { 8, {
    { 0, 0, 8, -1, 0 },                 /* ambient */
    { 2, 0, 8, 0, AMB_T },              /* transparency mode */
    { 3, 0, 8, 0, AMB_NC },             /* noise canceling mode */
    { 1, 0, 4, 2, B(1) },               /* adaptive */
    { 1, 4, 4, 2, B(0) },               /* manual */
    { 6, 0, 8, 2, B(2) },               /* transportation mode */
    { 4, 0, 8, 0, AMB_NC | AMB_T },     /* wind noise */
    { 5, 0, 8, 2, B(1) },               /* adaptive sensitivity */
}, 0 };
enum { A3957_AMB, A3957_TR, A3957_NC };
static const scq_setting_t a3957_settings[] = {
    SM_AMBIENT,
    SEL("TransparencyMode", "Transparency", CAT_SOUND, SL_SOUND_MODES, 2, O_TRANSPARENCY, IF(A3957_AMB, AMB_T)),
    SEL("NoiseCancelingMode", "Noise canceling", CAT_SOUND, SL_SOUND_MODES, 3, O_NC_A3957, IF(A3957_AMB, AMB_NC)),
    SM_MANUAL_1_5(1, 4, 4, IF(A3957_AMB, AMB_NC), IF(A3957_NC, B(0))),
    SM_WIND(4, IF(A3957_AMB, AMB_NC | AMB_T)), SM_WIND_DETECTED(4),
    SEL("TransportationMode", "Transport", CAT_SOUND, SL_SOUND_MODES, 6, O_TRANSPORT_A3957,
        IF(A3957_AMB, AMB_NC), IF(A3957_NC, B(2))),
    S_EQ, S_CYCLE, S_LIMIT, F_DUAL_CONN, F_LDAC, S_APO(O_APO_10_60), F_TOUCH_TONE, F_LOW_BATTERY,
    F_WEARING_TONE, F_WEARING_DET, F_SOUND_LEAK, F_GAMING,
    S_TWS, S_BATT_DUAL(10, 1), S_CASE(10, 1), S_FW_DUAL,
};
static const scq_group_t a3957_groups[] = {
    G_SOUND_MODES_STEPS, G_EQ, G_CYCLE, G_LIMIT, G_DUAL_CONN, G_LDAC, G_APO, G_TOUCH_TONE, G_LOW_BATTERY,
    G_WEARING_TONE, G_WEARING_DET, G_SOUND_LEAK, { SL_GAMING_MODE, 1, 0x10, 0x85, 0 },
};
static const scq_model_t m_a3957 = { "A3957", "Soundcore Liberty 5", 0, a3957_layout,
    a3957_settings, N(a3957_settings), a3957_groups, N(a3957_groups), &a3957_eq, 7, &a3957_mig };

/* ============================================================================================== */
/* A3959 Soundcore P30i / R50i NC                                                                 */
static int a3959_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_at(&c, SL_FW_DUAL, 10);
    scq_at(&c, SL_SERIAL, 16);
    scq_at(&c, SL_EQ, EQ_BYTES(1, 10));
    scq_skip(&c, 10 + 1 + 8);
    scq_at(&c, SL_CYCLE, 1);
    scq_at(&c, SL_SOUND_MODES, 7);
    scq_skip(&c, 1);
    scq_at(&c, SL_TOUCH_TONE, 1);
    scq_at(&c, SL_DUAL_CONN, 1);
    scq_at(&c, SL_SURROUND, 1);
    scq_at(&c, SL_APO, 2);
    scq_at(&c, SL_LOW_BATTERY, 1);
    scq_at(&c, SL_GAMING_MODE, 1);
    return done(&c);
}
EQ_COMMON(a3959_eq, 1, 10, common_settings_type_2, eq_drc, 1);
static void fix_a3959(uint8_t *b) { b[2] = b[0]; }
static const scq_migration_t a3959_mig = { 7, {
    { 0, 0, 8, -1, 0 },                 /* ambient */
    { 3, 0, 8, 0, AMB_NC },             /* noise canceling mode */
    { 1, 0, 4, 1, B(1) },               /* adaptive */
    { 1, 4, 4, 1, B(0) },               /* manual */
    { 6, 0, 8, 1, B(2) },               /* multi scene */
    { 4, 0, 8, 0, AMB_NC | AMB_T },     /* wind noise */
    { 5, 0, 8, -1, 0 },                 /* adaptive sensitivity */
}, fix_a3959 };
enum { A3959_AMB, A3959_NC };
static const scq_setting_t a3959_settings[] = {
    SM_AMBIENT,
    SEL("NoiseCancelingMode", "Noise canceling", CAT_SOUND, SL_SOUND_MODES, 3, O_NC_MANUAL_ADAPTIVE_SCENE, IF(A3959_AMB, AMB_NC)),
    SM_ADAPTIVE_RATIO(1),
    SM_MANUAL_1_5(1, 4, 4, IF(A3959_AMB, AMB_NC), IF(A3959_NC, B(0))),
    SM_WIND(4, IF(A3959_AMB, AMB_NC | AMB_T)), SM_WIND_DETECTED(4),
    RNG("AdaptiveNoiseCancelingSensitivityLevel", "Sensitivity", CAT_SOUND, SL_SOUND_MODES, 5, 0, 8, ENC_DIRECT,
        0, 10, 1, IF(A3959_AMB, AMB_NC), IF(A3959_NC, B(1))),
    SEL("MultiSceneNoiseCanceling", "Scene", CAT_SOUND, SL_SOUND_MODES, 6, O_NC_SCENE,
        IF(A3959_AMB, AMB_NC), IF(A3959_NC, B(2))),
    S_EQ, S_CYCLE, F_DUAL_CONN, F_SURROUND, S_APO(O_APO_10_60), F_TOUCH_TONE, F_LOW_BATTERY, F_GAMING,
    S_TWS, S_BATT_DUAL(10, 0), S_FW_DUAL,
};
static const scq_group_t a3959_groups[] = {
    G_SOUND_MODES_STEPS, G_EQ, G_CYCLE, G_DUAL_CONN, G_SURROUND, G_APO, G_TOUCH_TONE, G_LOW_BATTERY, G_GAMING,
};
static const scq_model_t m_a3959 = { "A3959", "Soundcore P30i / R50i NC", 0, a3959_layout,
    a3959_settings, N(a3959_settings), a3959_groups, N(a3959_groups), &a3959_eq, 7, &a3959_mig };

/* ============================================================================================== */
/* A3968 Soundcore Sport X20                                                                      */
static int a3968_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_at(&c, SL_FW_DUAL, 10);
    scq_at(&c, SL_SERIAL, 16);
    scq_skip(&c, 5);
    scq_at(&c, SL_CASE, 1);
    scq_at(&c, SL_EQ, EQ_BYTES(2, 10));
    scq_skip(&c, 1);
    scq_at(&c, SL_HEAR_ID, CUSTOM_HEAR_ID_END(2, 10));
    scq_skip(&c, 1 + 6 + 1);                    /* unknown, buttons, cycle (tws) */
    scq_at(&c, SL_SOUND_MODES, 6);
    scq_skip(&c, 1);
    scq_at(&c, SL_SURROUND, 1);
    scq_skip(&c, 1);
    scq_at(&c, SL_DUAL_CONN, 1);
    scq_at(&c, SL_TOUCH_TONE, 1);
    scq_at(&c, SL_APO, 2);
    return done(&c);
}
EQ_COMMON(a3968_eq, 2, 10, common_settings_type_2, eq_hid_end, 1);
static void fix_a3968(uint8_t *b) { b[5] = 0xff; }
static const scq_migration_t a3968_mig = { 0, { { 0 } }, fix_a3968 };
static const scq_setting_t a3968_settings[] = {
    SM_AMBIENT,
    SEL("TransparencyMode", "Transparency", CAT_SOUND, SL_SOUND_MODES, 2, O_TRANSPARENCY, IF(A3936_AMB, AMB_T)),
    SEL("NoiseCancelingMode", "Noise canceling", CAT_SOUND, SL_SOUND_MODES, 3, O_NC_MANUAL_ADAPTIVE, IF(A3936_AMB, AMB_NC)),
    SM_ADAPTIVE_NAMED(1, O_ADAPTIVE_NOISE_LEVEL),
    SELB("ManualNoiseCanceling", "Strength", CAT_SOUND, SL_SOUND_MODES, 1, 4, 4, O_MANUAL_NAMED,
         IF(A3936_AMB, AMB_NC), IF(A3936_NC, B(0))),
    SM_WIND(4, IF(A3936_AMB, AMB_NC | AMB_T)), SM_WIND_DETECTED(4),
    S_EQ, F_DUAL_CONN, S_APO(O_APO_10_60), F_SURROUND, F_TOUCH_TONE,
    S_TWS, S_BATT_DUAL(5, 0), S_CASE(5, 0), S_FW_DUAL,
};
static const scq_group_t a3968_groups[] = {
    G_SOUND_MODES_STEPS, G_EQ, G_DUAL_CONN, G_APO, G_SURROUND, G_TOUCH_TONE,
};
static const scq_model_t m_a3968 = { "A3968", "Soundcore Sport X20", 0, a3968_layout,
    a3968_settings, N(a3968_settings), a3968_groups, N(a3968_groups), &a3968_eq, 6, &a3968_mig };

/* ============================================================================================== */
/* D1101 Soundcore C50i                                                                           */
extern const scq_preset_t scq_presets_d1101_equalizer_settings[];
extern const unsigned scq_presets_d1101_equalizer_settings_count;
static int d1101_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_LEVELS, 2);
    scq_at(&c, SL_FW_DUAL, 10);
    scq_at(&c, SL_SERIAL, 16);
    scq_at(&c, SL_EQ, EQ_BYTES(1, 10));
    scq_skip(&c, 1 + 8 + 1);
    scq_at(&c, SL_LOW_BATTERY, 1);
    scq_at(&c, SL_DUAL_CONN, 1);
    scq_at(&c, SL_BUTTONS_OFF, 1);
    scq_at(&c, SL_APO, 2);
    scq_at(&c, SL_LDAC, 1);
    return done(&c);
}
EQ_COMMON(d1101_eq, 1, 10, d1101_equalizer_settings, eq_plain, 0);
static const scq_setting_t d1101_settings[] = {
    S_EQ, F_BUTTONS, F_DUAL_CONN, F_LOW_BATTERY, F_LDAC, S_APO(O_APO_HALF_HOUR),
    S_TWS, S_BATT_LEVELS(10, 1), S_FW_DUAL,
};
static const scq_group_t d1101_groups[] = { G_EQ, G_BUTTONS, G_DUAL_CONN, G_LOW_BATTERY, G_LDAC, G_APO };
static const scq_model_t m_d1101 = { "D1101", "Soundcore C50i", 0, d1101_layout,
    d1101_settings, N(d1101_settings), d1101_groups, N(d1101_groups), &d1101_eq, 0, 0 };

/* ============================================================================================== */
/* D1202 Soundcore P31i (and D1202C R60i NC)                                                      */
static int d1202_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_DUAL, 4);
    scq_at(&c, SL_FW_DUAL, 10);
    scq_at(&c, SL_SERIAL, 16);
    scq_skip(&c, 5);
    scq_at(&c, SL_CASE, 1);
    scq_at(&c, SL_EQ, EQ_BYTES(2, 10));
    scq_skip(&c, 1);
    scq_at(&c, SL_HEAR_ID, CUSTOM_HEAR_ID_END(2, 10));
    scq_skip(&c, 1 + 8 + 1);
    scq_at(&c, SL_SOUND_MODES, 8);
    scq_skip(&c, 1);
    scq_at(&c, SL_TOUCH_TONE, 1);
    scq_at(&c, SL_LOW_BATTERY, 1);
    scq_at(&c, SL_LDAC, 1);
    scq_at(&c, SL_DUAL_CONN, 1);
    scq_at(&c, SL_APO, 2);
    scq_at(&c, SL_LIMIT, 2);
    scq_at(&c, SL_X5, 1);
    return done(&c);
}
EQ_COMMON(d1202_eq, 2, 10, common_settings_type_2, eq_interleave, 0);
static void fix_d1202(uint8_t *b) { b[5] = 0; }
static const scq_migration_t d1202_mig = { 0, { { 0 } }, fix_d1202 };
enum { D1202_AMB, D1202_TR, D1202_NC };
static const scq_setting_t d1202_settings[] = {
    SM_AMBIENT,
    SEL("TransparencyMode", "Transparency", CAT_SOUND, SL_SOUND_MODES, 2, O_TRANSPARENCY, IF(D1202_AMB, AMB_T)),
    SEL("NoiseCancelingMode", "Noise canceling", CAT_SOUND, SL_SOUND_MODES, 3, O_NC_MANUAL_ADAPTIVE_SCENE, IF(D1202_AMB, AMB_NC)),
    SM_ADAPTIVE_NAMED(1, O_ADAPTIVE_STRENGTH),
    SM_MANUAL_1_5(1, 4, 4, IF(D1202_AMB, AMB_NC), IF(D1202_NC, B(0))),
    SEL("MultiSceneNoiseCanceling", "Scene", CAT_SOUND, SL_SOUND_MODES, 6, O_NC_SCENE,
        IF(D1202_AMB, AMB_NC), IF(D1202_NC, B(2))),
    SM_WIND(4, IF(D1202_AMB, AMB_NC | AMB_T)), SM_WIND_DETECTED(4),
    TOG("RealTimeAdaptiveNoiseCanceling", "Real-time adaptive", CAT_SOUND, SL_SOUND_MODES, 7,
        IF(D1202_AMB, AMB_NC), IF(D1202_NC, B(1))),
    S_EQ, S_LIMIT, F_DUAL_CONN, F_LDAC, S_APO(O_APO_10_60), F_TOUCH_TONE, F_LOW_BATTERY,
    S_TWS, S_BATT_DUAL(10, 1), S_CASE(10, 1), S_FW_DUAL,
};
static const scq_group_t d1202_groups[] = {
    G_SOUND_MODES_STEPS, G_EQ, G_LIMIT, G_DUAL_CONN, G_LDAC, G_APO, G_TOUCH_TONE, G_LOW_BATTERY,
};
static const scq_model_t m_d1202 = { "D1202", "Soundcore P31i", 0, d1202_layout,
    d1202_settings, N(d1202_settings), d1202_groups, N(d1202_groups), &d1202_eq, 8, &d1202_mig };
static const scq_model_t m_d1202c = { "D1202C", "Soundcore R60i NC", 0, d1202_layout,
    d1202_settings, N(d1202_settings), d1202_groups, N(d1202_groups), &d1202_eq, 8, &d1202_mig };

/* ============================================================================================== */
/* D1301 Soundcore Sleep A30: battery and versions                                                */
static int d1301_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_TWS, 2);
    scq_at(&c, SL_BATT_LEVELS, 2);
    scq_at(&c, SL_FW_DUAL, 10);
    scq_at(&c, SL_SERIAL, 16);
    return done(&c);
}
static const scq_setting_t d1301_settings[] = { S_TWS, S_BATT_LEVELS(10, 1), S_FW_DUAL };
static const scq_model_t m_d1301 = { "D1301", "Soundcore Sleep A30", 0, d1301_layout,
    d1301_settings, N(d1301_settings), 0, 0, 0, 0, 0 };

/* ============================================================================================== */
/* D1402 Soundcore Space 2                                                                        */
extern const scq_preset_t scq_presets_d1402_equalizer_settings[];
extern const unsigned scq_presets_d1402_equalizer_settings_count;
static int d1402_layout(const uint8_t *b, unsigned n, scq_layout_t *lo)
{
    scq_cur_t c;
    scq_cur_init(&c, b, n, lo);
    scq_at(&c, SL_BATT, 2);
    scq_at(&c, SL_FW, 5);
    scq_at(&c, SL_SERIAL, 16);
    scq_at(&c, SL_EQ, EQ_BYTES(1, 10));
    scq_at(&c, SL_X4, 1);                       /* EqualizerUnknownByte */
    scq_at(&c, SL_AGE, 1);
    scq_at(&c, SL_HEAR_ID, CUSTOM_HEAR_ID_END(1, 10));
    scq_skip(&c, 2 + 1 + 1);
    scq_at(&c, SL_CYCLE, 1);
    scq_skip(&c, 1);
    scq_at(&c, SL_SOUND_MODES, 6);
    scq_skip(&c, 1 + 1 + 2);                    /* unknown, 3D sound, unknown */
    scq_at(&c, SL_VOICE_PROMPT, 1);
    scq_at(&c, SL_LOW_BATTERY, 1);
    scq_at(&c, SL_LDAC, 1);
    scq_at(&c, SL_DUAL_CONN, 1);
    scq_at(&c, SL_APO, 2);
    scq_at(&c, SL_LIMIT, 2);
    scq_at(&c, SL_X5, 1);
    scq_skip(&c, 3);
    scq_at(&c, SL_AUTO_PLAY, 1);
    scq_at(&c, SL_X0, 1);                       /* "Hey Anka" wake word */
    return done(&c);
}
EQ_COMMON(d1402_eq, 1, 10, d1402_equalizer_settings, eq_d1402, 0);
static const scq_migration_t d1402_mig = { 2, {
    { 0, 0, 8, -1, 0 }, { 1, 4, 4, 0, AMB_NC },
}, 0 };
static const scq_setting_t d1402_settings[] = {
    SM_AMBIENT, SM_MANUAL_1_5(1, 4, 4, IF(0, AMB_NC)),
    S_EQ, S_CYCLE, S_LIMIT, F_DUAL_CONN, F_LDAC, S_APO(O_APO_30_300), F_AUTO_PLAY, F_LOW_BATTERY, F_VOICE_PROMPT,
    TOG("HeyAnkaWakeWord", "\"Hey Anka\"", CAT_GENERAL, SL_X0, 0),
    S_BATT_SINGLE(10, 1), S_FW,
};
static const scq_group_t d1402_groups[] = {
    G_SOUND_MODES_STEPS, G_EQ, G_CYCLE, G_LIMIT, G_DUAL_CONN, G_LDAC, G_APO, G_AUTO_PLAY, G_LOW_BATTERY,
    { SL_VOICE_PROMPT, 1, 0x01, 0xae, 0 }, { SL_X0, 1, 0x18, 0x83, 0 },
};
static const scq_model_t m_d1402 = { "D1402", "Soundcore Space 2", 0, d1402_layout,
    d1402_settings, N(d1402_settings), d1402_groups, N(d1402_groups), &d1402_eq, 6, &d1402_mig };

/* ---- the list, in the order the headset menu shows it ----------------------------------------- */
const scq_model_t *const scq_models[] = {
    &m_a3955, &m_a3004, &m_a3005, &m_a3027, &m_a3028, &m_a3029, &m_a3030, &m_a3031, &m_a3033, &m_a3035,
    &m_a3040, &m_a3062, &m_a3116, &m_a3330, &m_a3388, &m_a3876, &m_a3909, &m_a3926, &m_a3930, &m_a3931,
    &m_a3933, &m_a3935, &m_a3936, &m_a3939, &m_a3944, &m_a3945, &m_a3947, &m_a3948, &m_a3949, &m_a3951,
    &m_a3952, &m_a3953, &m_a3954, &m_a3957, &m_a3959, &m_a3968, &m_d1101, &m_d1202, &m_d1202c, &m_d1301,
    &m_d1402,
};
const unsigned scq_model_count = sizeof scq_models / sizeof scq_models[0];

const scq_model_t *scq_model_by_code(const char *code)
{
    for (unsigned i = 0; i < scq_model_count; i++) {
        const char *a = scq_models[i]->code, *b = code;
        while (*a && *a == *b) { a++; b++; }
        if (!*a && !*b) return scq_models[i];
    }
    return 0;
}
