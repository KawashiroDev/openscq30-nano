/*
 * scq_device.h — Soundcore headphones as OpenSCQ30 sees them: a model, its state, its settings.
 *
 * OpenSCQ30 (github.com/Oppzippy/OpenSCQ30, GPL-3.0-or-later) describes each model as a state packet
 * layout plus a list of modules (battery, sound modes, equalizer, flags, ...), and every module shows
 * settings with an id (SettingId) and sets them by sending a packet. This is the same, in C:
 *
 *   - the state is the body of the model's 0x01 0x01 packet, kept as received (plus a few bytes of
 *     state the packet does not carry). The model's layout function finds where each field ("slot")
 *     is in it; packets that update one field (sound modes, battery, ...) are written into place;
 *   - a setting reads and writes one field of a slot. Changing settings edits a copy of the state,
 *     then every group (a slot sent with one command) that changed becomes a packet, in module order,
 *     as OpenSCQ30's state modifiers do.
 *
 * Setting ids and option keys are OpenSCQ30's, so its own device tests run against this
 * (tests/test_device.c, tests/openscq30_cases.c).
 *
 * Freestanding: no libc, no allocation, and no floating point outside the equalizer's DRC.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef SCQ_DEVICE_H
#define SCQ_DEVICE_H

#include <stdint.h>
#include "scq_proto.h"

/* ---- slots: fields of the state ---------------------------------------------------------- */
enum {
    SL_TWS,             /* host device, connected (2) */
    SL_BATT,            /* single battery: level, charging (2); level only for "battery level" models */
    SL_BATT_DUAL,       /* left, right, left charging, right charging (4) */
    SL_BATT_LEVELS,     /* left, right levels only (2) */
    SL_CASE,            /* case battery level (1) */
    SL_FW,              /* "NN.NN" (5) */
    SL_FW_DUAL,         /* left "NN.NN", right "NN.NN" (10) */
    SL_SERIAL,          /* 16 characters */
    SL_EQ,              /* preset id (le16) then channels x bands bytes */
    SL_EQ_DRC,          /* bytes the device keeps after the equalizer: DRC bands (model specific) */
    SL_GENDER,
    SL_AGE,
    SL_HEAR_ID,         /* a hear id block, layout known to the model's equalizer builder */
    SL_HEAR_ID_STATE,   /* a3955/a3953: hear id initialised marker */
    SL_SOUND_MODES,     /* the bytes of the model's 0x06 0x81 packet */
    SL_CYCLE,           /* ambient sound mode cycle (1) */
    SL_APO,             /* auto power off: enabled, duration index (2) */
    SL_LIMIT,           /* limit high volume: enabled, dB, refresh rate (3) */
    SL_DUAL_CONN,       /* dual connections enabled (1) */
    SL_TOUCH_TONE, SL_GAMING_MODE, SL_SOUND_LEAK, SL_SURROUND, SL_AUTO_PLAY, SL_WEARING_TONE,
    SL_TOUCH_LOCK, SL_LOW_BATTERY, SL_WEARING_DETECTION, SL_VOICE_PROMPT, SL_LDAC, SL_BUTTONS_OFF,
    SL_X0, SL_X1, SL_X2, SL_X3, SL_X4, SL_X5,   /* model specific */
    SL_COUNT
};

/* State bytes past the packet, for what the packet does not carry (tracked from what we send). */
#define SCQ_LOCAL_BYTES  48u
#define SCQ_LOCAL        SCQ_RX_MAX_BODY     /* offset of the first local byte */
#define SCQ_STATE_MAX    (SCQ_RX_MAX_BODY + SCQ_LOCAL_BYTES)

/* ---- settings ------------------------------------------------------------------------------ */
typedef enum {
    SK_SELECT,          /* a byte field: one of opts[] */
    SK_TOGGLE,          /* a bit */
    SK_RANGE,           /* a number, stored through enc */
    SK_APO,             /* auto power off: "disabled" or one of opts[] (an index) */
    SK_EQ_PRESET,       /* equalizer preset (optional select: none when custom) */
    SK_EQ_BANDS,        /* equalizer volume adjustments */
    SK_INFO,            /* read only text, see info */
} scq_kind_t;

typedef enum {
    INFO_TEXT,          /* the field's bytes as text (firmware, serial) */
    INFO_LEVEL,         /* "level/max" (max, offset in the setting) */
    INFO_YESNO,         /* charging: "Yes" / "No" */
    INFO_HOST,          /* "Left" / "Right" */
    INFO_BOOL,          /* "true" / "false" */
    INFO_RATIO5,        /* "n/5" */
    INFO_OPTION,        /* opts[] key */
    INFO_FW,            /* "NN.NN" firmware version, empty when absent */
    INFO_TWS,           /* "Connected" / "Disconnected" */
} scq_info_t;

typedef enum { ENC_DIRECT = 0, ENC_6_MINUS, ENC_MINUS_6, ENC_INVERT } scq_enc_t;

typedef enum { CAT_INFO = 0, CAT_SOUND, CAT_EQ, CAT_GENERAL } scq_cat_t;

typedef struct {
    const char *key;        /* OpenSCQ30's option name */
    const char *label;      /* shown on the iPod */
    uint8_t value;          /* raw field value */
} scq_opt_t;

/* Shown only while another setting of the model has one of some values. */
typedef struct {
    uint8_t setting;        /* 1 + index into the model's settings; 0: no condition */
    uint8_t _pad;
    uint16_t values;        /* bit v set: shown while that setting's raw value is v */
} scq_cond_t;

typedef struct scq_setting {
    const char *id;         /* OpenSCQ30 SettingId */
    const char *label;
    uint8_t kind;           /* scq_kind_t */
    uint8_t cat;            /* scq_cat_t */
    uint8_t slot;
    uint8_t byte;           /* offset inside the slot */
    uint8_t shift, bits;    /* field inside the byte (bits 8: whole byte) */
    uint8_t info;           /* scq_info_t for SK_INFO */
    uint8_t enc;            /* scq_enc_t for SK_RANGE */
    int16_t min, max;       /* SK_RANGE: user values; INFO_LEVEL: max level, level offset */
    uint8_t step, len;      /* SK_RANGE step; INFO_TEXT length */
    const scq_opt_t *opts;
    uint8_t n_opts;
    scq_cond_t cond[2];
} scq_setting_t;

/* ---- equalizer ----------------------------------------------------------------------------- */
typedef struct {
    uint16_t id;
    const char *name;       /* OpenSCQ30's name */
    const char *label;
    uint8_t n;
    int16_t bands[10];
} scq_preset_t;

typedef struct scq_dev scq_dev_t;
typedef struct scq_eq {
    uint8_t channels, bands;        /* stored in the state */
    uint8_t visible;                /* shown and editable (<= bands) */
    uint8_t fraction;               /* 1: tenths of a dB */
    int16_t min, max;               /* stored range (CommonEqualizerConfiguration: -120..134) */
    int16_t edit_min, edit_max;     /* custom range shown (common: -60..60) */
    uint16_t custom_id;             /* preset id of a custom EQ, 0xffff: no custom EQ */
    uint8_t preset_id_bytes;        /* 2 (le16), 1 (a3116) */
    uint8_t needs_tws;              /* equalizer_tws: only while both earbuds are connected */
    const scq_preset_t *presets;
    const unsigned *n_presets;
    const uint16_t *band_hz;
    /* Build the packet(s) that set the equalizer in st (a copy being edited). Returns bytes written. */
    unsigned (*build)(const scq_dev_t *d, const uint8_t *st, uint8_t *out, unsigned cap);
} scq_eq_t;

/* ---- groups: what one set command sends ------------------------------------------------------ */
typedef struct scq_group {
    uint8_t slot;
    uint8_t len;            /* bytes of the slot sent (0: the whole slot as laid out) */
    uint8_t c0, c1;
    /* Optional: build the packets for a change from cur to want (both whole states). */
    unsigned (*build)(const scq_dev_t *d, const uint8_t *cur, const uint8_t *want,
                      uint8_t *out, unsigned cap);
} scq_group_t;

/* ---- sound modes that change in steps (common/modules/sound_modes_v2/migration_planner.rs) ------ */
/* A field can only change while its parent field has one of some values: the device ignores, say, a
 * noise canceling strength sent while not in noise canceling. Changes go through the shortest path of
 * one-field steps, each sent as a whole 0x06 0x81 packet. */
typedef struct {
    uint8_t byte, shift, bits;
    int8_t parent;              /* index of the parent field, -1: none */
    uint16_t parent_values;     /* bit v: may change while the parent is v */
} scq_mfield_t;

typedef struct {
    uint8_t n;
    scq_mfield_t f[8];
    /* Optional: bytes the model's packet derives from the fields (a3035 repeats the mode, ...). */
    void (*fix)(uint8_t *body);
} scq_migration_t;

/* ---- models ---------------------------------------------------------------------------------- */
typedef struct {
    int16_t off[SL_COUNT];          /* offset of each slot in the state, -1 absent */
    uint8_t len[SL_COUNT];
} scq_layout_t;

enum {
    MF_NO_CHECKSUM = 1u << 0,       /* packets carry no checksum byte (a3116) */
    MF_ASK_SERIAL  = 1u << 1,       /* serial and firmware come from 0x01 0x05, not the state */
    MF_ASK_LDAC    = 1u << 2,       /* LDAC comes from 0x01 0x7f */
    MF_ASK_VOICE   = 1u << 3,       /* voice prompt comes from 0x01 0x10 */
};

typedef struct scq_model {
    const char *code;               /* "A3955" */
    const char *name;               /* "Soundcore P40i" */
    uint8_t flags;                  /* MF_* */
    /* Find the slots in a state packet body. 0 if it is not one of this model's. */
    int (*layout)(const uint8_t *b, unsigned n, scq_layout_t *lo);
    const scq_setting_t *settings;
    uint8_t n_settings;
    const scq_group_t *groups;      /* in OpenSCQ30's module order */
    uint8_t n_groups;
    const scq_eq_t *eq;             /* 0: none */
    uint8_t sound_modes_len;        /* bytes of a 0x06 0x01 update */
    const scq_migration_t *migration;   /* sound modes sent in steps (group scq_sound_modes_steps) */
} scq_model_t;

extern const scq_model_t *const scq_models[];
extern const unsigned scq_model_count;
const scq_model_t *scq_model_by_code(const char *code);

/* ---- a connected device ---------------------------------------------------------------------- */
struct scq_dev {
    const scq_model_t *model;
    uint8_t valid;                  /* a state packet has been parsed */
    uint16_t len;                   /* bytes of the state packet body */
    scq_layout_t lo;
    uint8_t st[SCQ_STATE_MAX];
};

void scq_dev_init(scq_dev_t *d, const scq_model_t *m);
/* Apply an inbound packet. Returns 1 if the state changed. */
int scq_dev_apply(scq_dev_t *d, const scq_packet_t *pkt);
/* Requests to send after connecting: the state, then what the model asks for (MF_ASK_*), back to
 * back. Returns the bytes written. */
unsigned scq_dev_requests(const scq_dev_t *d, uint8_t *out, unsigned cap);

/* Settings that this device's state has (layout found their slot). */
int scq_dev_has(const scq_dev_t *d, const scq_setting_t *s);
/* Shown now: has it, and its conditions hold. */
int scq_dev_visible(const scq_dev_t *d, const scq_setting_t *s);
const scq_setting_t *scq_dev_setting(const scq_dev_t *d, const char *id);

/* Raw value of a select / toggle / range field (before ENC), or -1. */
int scq_dev_raw(const scq_dev_t *d, const scq_setting_t *s);
/* Value in user terms: option index (SK_SELECT, SK_APO: 0 = disabled, i+1 = opts[i]),
 * 0/1 (SK_TOGGLE), number (SK_RANGE), preset index or -1 custom (SK_EQ_PRESET). */
int scq_dev_get(const scq_dev_t *d, const scq_setting_t *s);
/* Equalizer: channel 1 visible bands (tenths of a dB when fraction). Returns the band count. */
unsigned scq_dev_get_eq(const scq_dev_t *d, int16_t *bands);
/* Read-only and select values as OpenSCQ30 prints them ("2/5", "NoiseCanceling", "true"...). */
void scq_dev_text(const scq_dev_t *d, const scq_setting_t *s, char *out, unsigned cap);
/* Equalizer is editable right now (needs_tws: both earbuds connected). */
int scq_dev_eq_available(const scq_dev_t *d);

/* A batch of changes, applied in order to a copy of the state. */
typedef struct {
    const scq_setting_t *s;
    int value;                  /* as scq_dev_get */
    const int16_t *bands;       /* SK_EQ_BANDS: visible bands */
} scq_change_t;
/* Build the packets for the changes, back to back, into out. Returns the bytes written (0: nothing
 * to send). The state is not changed; scq_dev_commit applies the same changes to it (what the page
 * shows until the headset says otherwise). */
unsigned scq_dev_set(const scq_dev_t *d, const scq_change_t *ch, unsigned n, uint8_t *out, unsigned cap);
void scq_dev_commit(scq_dev_t *d, const scq_change_t *ch, unsigned n);
/* Walk packets built by scq_dev_set / scq_dev_requests. */
unsigned scq_packet_len(const uint8_t *p, unsigned avail);

/* ---- helpers for model definitions (scq_models.c) --------------------------------------------- */
typedef struct {
    const uint8_t *b;
    unsigned n, pos;
    int ok;
    scq_layout_t *lo;
} scq_cur_t;

void scq_cur_init(scq_cur_t *c, const uint8_t *b, unsigned n, scq_layout_t *lo);
void scq_at(scq_cur_t *c, unsigned slot, unsigned len);   /* slot here, then skip len */
void scq_skip(scq_cur_t *c, unsigned len);
uint8_t scq_peek(const scq_cur_t *c, unsigned ahead);
int scq_left(const scq_cur_t *c);

const uint8_t *scq_slot(const scq_dev_t *d, const uint8_t *st, unsigned slot);
unsigned scq_sound_modes_steps(const scq_dev_t *d, const uint8_t *cur, const uint8_t *want,
                               uint8_t *out, unsigned cap);
unsigned scq_put_eq_bands(const scq_dev_t *d, const uint8_t *st, uint8_t *o, int drc);
unsigned scq_emit(uint8_t *out, unsigned cap, const scq_dev_t *d, uint8_t c0, uint8_t c1,
                  const uint8_t *body, unsigned n);

#endif
