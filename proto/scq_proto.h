/*
 * scq_proto.h — the Soundcore control protocol, as spoken by the Soundcore P40i (model A3955).
 *
 * A C port of the relevant parts of OpenSCQ30 (github.com/Oppzippy/OpenSCQ30, GPL-3.0-or-later):
 *   lib/src/devices/soundcore/common/packet.rs           framing + checksum
 *   lib/src/devices/soundcore/a3955/...                   the P40i state packet and its set packets
 *   lib/src/devices/soundcore/common/structures/...       the shared structures those use
 *
 * Freestanding: no libc, no floating point (the nano resident is built soft-float and must stay
 * free of FP instructions), no allocation. Used by both the resident (parse) and the app (build).
 */
#ifndef SCQ_PROTO_H
#define SCQ_PROTO_H

#include <stdint.h>

/* ---- framing ------------------------------------------------------------------------------ */
/* outbound: 08 ee 00 00 00 | cmd0 cmd1 | len_lo len_hi | body | checksum
 * inbound:  09 ff 00 00 01 | cmd0 cmd1 | len_lo len_hi | body | checksum
 * len counts the whole packet including the checksum; checksum = sum of all prior bytes (mod 256). */
#define SCQ_HDR_LEN      9u
#define SCQ_MAX_PACKET   600u

uint8_t scq_checksum(const uint8_t *p, unsigned n);

/* Build an outbound packet into out (cap bytes). Returns its length, 0 if it does not fit. */
unsigned scq_encode(uint8_t *out, unsigned cap, uint8_t c0, uint8_t c1,
                    const uint8_t *body, unsigned body_len);

typedef struct {
    uint8_t cmd0, cmd1;
    const uint8_t *body;     /* points into the reassembly buffer; valid until the next push */
    unsigned body_len;
} scq_packet_t;

/* Byte-stream reassembly: the transport delivers arbitrary chunks (RFCOMM frames split packets). */
typedef struct {
    uint8_t buf[1024];
    unsigned len;
    unsigned consumed;       /* bytes of buf already handed out as packets / discarded */
    unsigned dropped;        /* bytes discarded while resynchronising (diagnostics) */
    unsigned bad_checksum;   /* packets dropped for a checksum mismatch (diagnostics) */
} scq_rx_t;

void scq_rx_reset(scq_rx_t *rx);
/* Append bytes. Returns the number accepted (the rest is dropped if the buffer is full). */
unsigned scq_rx_push(scq_rx_t *rx, const uint8_t *data, unsigned n);
/* Take the next complete, checksum-valid inbound packet. Returns 1 and fills *pkt, or 0 if none yet. */
int scq_rx_next(scq_rx_t *rx, scq_packet_t *pkt);

/* ---- commands ----------------------------------------------------------------------------- */
#define SCQ_CMD_STATE              0x01, 0x01   /* request (empty body) / response: full state */
#define SCQ_CMD_TWS_STATUS         0x01, 0x02
#define SCQ_CMD_BATTERY_LEVEL      0x01, 0x03   /* inbound: left, right[, ?, ?] */
#define SCQ_CMD_BATTERY_CHARGING   0x01, 0x04   /* inbound: left, right */
#define SCQ_CMD_SOUND_MODES_UPDATE 0x06, 0x01   /* inbound: 7-byte sound modes */
#define SCQ_CMD_SET_SOUND_MODES    0x06, 0x81
#define SCQ_CMD_SET_EQUALIZER      0x03, 0x87
#define SCQ_CMD_SET_ANC_PERSONAL   0x03, 0x90
#define SCQ_CMD_SET_TOUCH_TONE     0x01, 0x83
#define SCQ_CMD_SET_LOW_BATTERY    0x10, 0x82
#define SCQ_CMD_SET_AUTO_POWER_OFF 0x01, 0x86
#define SCQ_CMD_SET_LIMIT_VOLUME   0x20, 0x82
#define SCQ_CMD_SET_LIMIT_REFRESH  0x20, 0x81
#define SCQ_CMD_SET_IMMERSIVE      0x12, 0x81
#define SCQ_CMD_SET_DUAL_CONN      0x0b, 0x84

/* ---- P40i (A3955) state ------------------------------------------------------------------- */
enum { SCQ_AMBIENT_NC = 0, SCQ_AMBIENT_TRANSPARENCY = 1, SCQ_AMBIENT_NORMAL = 2 };
enum { SCQ_NCMODE_MANUAL = 0, SCQ_NCMODE_ADAPTIVE = 1, SCQ_NCMODE_MULTISCENE = 2 };
enum { SCQ_ADAPTIVE_WEAK = 1, SCQ_ADAPTIVE_MODERATE = 2, SCQ_ADAPTIVE_STRONG = 3 };
enum { SCQ_SCENE_TRANSPORT = 0, SCQ_SCENE_OUTDOOR = 1, SCQ_SCENE_INDOOR = 2 };
enum { SCQ_TRANSP_FULL = 0, SCQ_TRANSP_VOCAL = 1 };
enum { SCQ_IMMERSIVE_OFF = 0, SCQ_IMMERSIVE_GAMING = 1, SCQ_IMMERSIVE_MOVIE = 2 };

typedef struct {
    uint8_t ambient;          /* SCQ_AMBIENT_* */
    uint8_t manual_level;     /* 1..5 (high nibble of byte 1) */
    uint8_t adaptive;         /* SCQ_ADAPTIVE_* (low nibble of byte 1) */
    uint8_t transparency;     /* SCQ_TRANSP_* */
    uint8_t nc_mode;          /* SCQ_NCMODE_* */
    uint8_t wind;             /* bit0 suppression enabled, bit1 wind detected */
    uint8_t adaptive_sens;    /* raw byte, passed through */
    uint8_t scene;            /* SCQ_SCENE_* (multi-scene ANC) */
} scq_sound_modes_t;

void scq_sound_modes_parse(scq_sound_modes_t *sm, const uint8_t b[7]);
void scq_sound_modes_bytes(const scq_sound_modes_t *sm, uint8_t out[7]);

#define SCQ_EQ_BANDS     10u
#define SCQ_EQ_CHANNELS  2u
#define SCQ_EQ_CUSTOM_ID 0xfefeu
#define SCQ_EQ_MIN       (-120)   /* tenths of a dB */
#define SCQ_EQ_MAX       134

typedef struct {
    uint8_t valid;

    uint8_t host_device, tws_connected;
    uint8_t batt_l, batt_r;           /* 0..5 */
    uint8_t chg_l, chg_r;             /* 0/1 */
    uint8_t batt_case;                /* 0..5, 255 unknown */
    char fw_l[6], fw_r[6];            /* "01.61"; empty if the bud is absent */
    char serial[17];

    uint16_t eq_preset;               /* preset id, or SCQ_EQ_CUSTOM_ID */
    uint8_t eq_present[SCQ_EQ_CHANNELS];
    int16_t eq[SCQ_EQ_CHANNELS][SCQ_EQ_BANDS];

    /* HearID, kept raw: the set-equalizer packet must send it back. */
    uint8_t hear_id_initialized;      /* state byte != 0xff */
    uint8_t hear_id_raw[48];          /* enabled, 2x10 vols, be32 time, type, 2x10 custom vols, genre(2) */

    uint8_t buttons[8];
    uint8_t mode_cycle;
    scq_sound_modes_t sm;
    uint8_t anc_personal;
    uint8_t touch_tone;
    uint8_t dual_connections;
    uint8_t limit_enabled, limit_db, limit_refresh;
    uint8_t apo_enabled, apo_index;   /* index into 10/20/30/60 minutes */
    uint8_t low_battery_prompt;

    uint8_t immersive;                /* not in the state packet: tracked from what we set */
} scq_state_t;

/* Parse a 0x01 0x01 response body. Returns 1 on success, 0 if the body is too short. */
int scq_parse_state(scq_state_t *st, const uint8_t *body, unsigned len);

/* Apply any inbound packet to the state (state response, sound mode / battery updates...).
 * Returns 1 if the state changed. */
int scq_apply_packet(scq_state_t *st, const scq_packet_t *pkt);

/* ---- equalizer ---------------------------------------------------------------------------- */
typedef struct {
    const char *name;
    uint16_t id;
    int8_t bands[SCQ_EQ_BANDS];       /* tenths of a dB / 1 (values fit in int8: -120..60) */
} scq_eq_preset_t;

#define SCQ_EQ_PRESET_COUNT 22u
extern const scq_eq_preset_t scq_eq_presets[SCQ_EQ_PRESET_COUNT];
const scq_eq_preset_t *scq_eq_preset_by_id(uint16_t id);

/* OpenSCQ30's VolumeAdjustments::apply_drc (bit-exact). in/out: 10 bands, tenths of a dB. */
void scq_eq_apply_drc(const int16_t in[SCQ_EQ_BANDS], int16_t out[SCQ_EQ_BANDS]);

/* ---- outbound builders (return packet length, 0 on overflow) ------------------------------ */
unsigned scq_build_request_state(uint8_t *out, unsigned cap);
unsigned scq_build_set_sound_modes(uint8_t *out, unsigned cap, const scq_sound_modes_t *sm);
/* Equalizer: preset_id with the same 10 bands on both channels. */
unsigned scq_build_set_equalizer(uint8_t *out, unsigned cap, const scq_state_t *st,
                                 uint16_t preset_id, const int16_t bands[SCQ_EQ_BANDS]);
unsigned scq_build_set_preset(uint8_t *out, unsigned cap, const scq_state_t *st, uint16_t preset_id);
/* Custom EQ from the 8 visible bands (-60..60 tenths of a dB); bands 9 and 10 are fixed at 0. */
unsigned scq_build_set_custom_eq(uint8_t *out, unsigned cap, const scq_state_t *st, const int16_t visible[8]);
unsigned scq_build_set_flag(uint8_t *out, unsigned cap, uint8_t c0, uint8_t c1, int on);
unsigned scq_build_set_auto_power_off(uint8_t *out, unsigned cap, int enabled, unsigned index);
unsigned scq_build_set_limit_volume(uint8_t *out, unsigned cap, int enabled, unsigned db);
unsigned scq_build_set_immersive(uint8_t *out, unsigned cap, unsigned mode);

/* Optimistically apply a successfully-acknowledged outbound packet to the state (the P40i only
 * echoes sound modes; everything else is confirmed by re-reading the state). */
void scq_apply_sent(scq_state_t *st, const uint8_t *pkt, unsigned len);

#endif
