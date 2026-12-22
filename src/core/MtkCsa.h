// <wtl> project: wtlwireless | file: src/core/MtkCsa.h | author: watchthelight </wtl>
// SPDX-License-Identifier: ISC
// Channel switch announcements of the joined AP, read from a beacon / probe response or a CSA action frame, and the
// channel width the link should use after the switch. Plain C with no kernel calls so tests/mtk_csa_test.c runs it on the
// host. The element formats are IEEE 802.11-2020 9.4.2.18 (Channel Switch Announcement, 37), 9.4.2.52 (Extended Channel
// Switch Announcement, 60), 9.4.2.19 (Secondary Channel Offset, 62), 9.4.2.160 (Wide Bandwidth Channel Switch, 194) and
// 9.4.2.162 (Channel Switch Wrapper, 196); the parser is our own. What the driver does with the result (csaService in
// MtkJoin.cpp) is the mt76 sequence. mtk_chan_width is the width rule parseAp() had inline, moved here so a switch and a
// join use the same one.

#ifndef MTK_CSA_H
#define MTK_CSA_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MTK_CSA_F_CSA  0x01       // element 37 seen
#define MTK_CSA_F_ECSA 0x02       // element 60, or the Extended Channel Switch Announcement action frame
#define MTK_CSA_F_SCO  0x04       // element 62 seen
#define MTK_CSA_F_WIDE 0x08       // element 194, alone or inside the Channel Switch Wrapper (196)
#define MTK_CSA_F_BAD  0x80       // an element ran past the end or had a short body; it and what followed were ignored

struct mtk_csa {
    uint8_t flags;                // MTK_CSA_F_*
    uint8_t mode;                 // 1: the AP asks for no transmissions until the switch
    uint8_t new_ch;               // new primary channel, 0 = no announcement
    uint8_t count;                // beacon intervals until the switch (0 = any time now)
    uint8_t op_class;             // new operating class (ECSA only), 0 = none
    uint8_t sco;                  // element 62: 0 none, 1 secondary above, 3 secondary below
    uint8_t wide_width;           // element 194: 0 20/40, 1 80 (or 160 / 80+80 in the VHT encoding), 2 160, 3 80+80
    uint8_t wide_seg0, wide_seg1; // element 194 centre segments (kept for the property, the width rule does not need them)
    uint8_t cur_ch;               // DS Parameter Set (3), else HT Operation primary (61): where the AP is now, 0 = unknown
};

// ies = the elements after the fixed fields of a beacon or probe response. Returns 1 when they carry an announcement
// (37 or 60 with a non-zero channel; 60 wins when both are present), else 0. *out is always filled (zeroed first).
int mtk_csa_parse(const uint8_t *ies, size_t len, struct mtk_csa *out);

// body = an action frame from its category byte on. Spectrum Management CSA (category 0, action 4: elements follow) or
// Public Extended CSA (category 4, action 4: mode, operating class, channel, count, then elements). Returns 1 / 0 as above.
int mtk_csa_parse_action(const uint8_t *body, size_t len, struct mtk_csa *out);

// A whole 802.11 action frame (header from frame control on). Returns 1 only for an unprotected Spectrum Management CSA or
// Public ECSA action sent by bssid (addr2 and addr3 both) to mac or a group address; a frame from any other transmitter or
// BSS returns 0 with *out zeroed.
int mtk_csa_action_frame(const uint8_t *f, size_t flen, const uint8_t mac[6], const uint8_t bssid[6], struct mtk_csa *out);

// Width (0 = 20, 1 = 40, 2 = 80 MHz, the CMD_CBW_* values) and centre channel of primary channel ch, the rule of a join:
// 40 MHz when ht40 and sco is set (1 above, else below), 80 MHz on a 5 GHz channel when vht80 (160 is used as 80), then
// capped at max_bw (a 40 MHz cap keeps the sco side, a 20 MHz cap or no sco gives 20).
void mtk_chan_width(uint8_t ch, int ht40, uint8_t sco, int vht80, uint8_t max_bw, uint8_t *bw, uint8_t *center);

// The channel to follow for a link on cur_ch at width cur_bw. ht / vht: the AP offers HT / VHT (parseAp's apHt / apVht).
// The width comes from elements 194 / 62, else from the operating class, else the current width is kept where the new
// 5 GHz primary has the same kind of block (2.4 GHz falls back to 20 MHz). Returns 0 with *bw and *center filled, or -1
// when the switch cannot be followed here (no channel, band change, operating class we do not know or do not join on).
int mtk_csa_target(const struct mtk_csa *c, uint8_t cur_ch, uint8_t cur_bw, int ht, int vht, uint8_t max_bw,
                   uint8_t *bw, uint8_t *center);

#ifdef __cplusplus
}
#endif

#endif
