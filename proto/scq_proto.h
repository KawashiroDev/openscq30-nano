/*
 * scq_proto.h — Soundcore packet framing, as OpenSCQ30 (github.com/Oppzippy/OpenSCQ30,
 * GPL-3.0-or-later) speaks it: lib/src/devices/soundcore/common/packet.rs, and the equalizer's
 * dynamic range compression (common/structures/volume_adjustments.rs).
 *
 * Freestanding: no libc, no allocation. The DRC uses doubles, which the nano builds turn into
 * libgcc's integer routines (soft-float), so there are no FP instructions.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef SCQ_PROTO_H
#define SCQ_PROTO_H

#include <stdint.h>

/* outbound: 08 ee 00 00 00 | cmd0 cmd1 | len_lo len_hi | body | checksum
 * inbound:  09 ff 00 00 01 | cmd0 cmd1 | len_lo len_hi | body | checksum
 * len counts the whole packet; checksum = sum of all prior bytes (mod 256). A few models (a3116)
 * send no checksum: then len counts up to the end of the body. */
#define SCQ_HDR_LEN      9u
#define SCQ_MAX_PACKET   600u
#define SCQ_RX_MAX_BODY  (SCQ_MAX_PACKET - SCQ_HDR_LEN)

uint8_t scq_checksum(const uint8_t *p, unsigned n);

/* Build an outbound packet into out (cap bytes). Returns its length, 0 if it does not fit. */
unsigned scq_encode(uint8_t *out, unsigned cap, uint8_t c0, uint8_t c1,
                    const uint8_t *body, unsigned body_len, int checksum);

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
    uint8_t checksum;        /* 1: packets end with a checksum (the default) */
} scq_rx_t;

void scq_rx_reset(scq_rx_t *rx, int checksum);
/* Append bytes. Returns the number accepted (the rest is dropped if the buffer is full). */
unsigned scq_rx_push(scq_rx_t *rx, const uint8_t *data, unsigned n);
/* Take the next complete, checksum-valid inbound packet. Returns 1 and fills *pkt, or 0 if none yet. */
int scq_rx_next(scq_rx_t *rx, scq_packet_t *pkt);

/* OpenSCQ30's VolumeAdjustments::apply_drc (bit-exact) for 8 visible bands, tenths of a dB.
 * out gets `bands` values: 8 compressed, then 0 and -120 for bands 9 and 10. */
void scq_eq_apply_drc(const int16_t *in, int16_t *out, unsigned bands, int16_t min, int16_t max);

#endif
