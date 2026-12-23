// <wtl> project: wtlwireless | file: src/core/MtkCsa.c | author: watchthelight </wtl>
// SPDX-License-Identifier: ISC
// See MtkCsa.h.

#include "MtkCsa.h"
#include <string.h>

// One announcement as an element carries it, before 37 and 60 are merged
struct ann {
    uint8_t seen, mode, op, ch, count;
};

static void wide(const uint8_t *b, uint8_t l, struct mtk_csa *out) {
    if (l < 3) { out->flags |= MTK_CSA_F_BAD; return; }
    out->flags |= MTK_CSA_F_WIDE;
    out->wide_width = b[0];
    out->wide_seg0 = b[1];
    out->wide_seg1 = b[2];
}

// Channel Switch Wrapper body: subelements in element format, of which only the Wide Bandwidth Channel Switch matters
static void wrapper(const uint8_t *p, size_t len, struct mtk_csa *out) {
    const uint8_t *end = p + len;
    while (p + 2 <= end && p + 2 + p[1] <= end) {
        if (p[0] == 194) wide(p + 2, p[1], out);
        p += 2 + p[1];
    }
    if (p != end) out->flags |= MTK_CSA_F_BAD;
}

static void walk(const uint8_t *p, size_t len, struct mtk_csa *out, struct ann *csa, struct ann *ecsa, uint8_t *ds, uint8_t *ht) {
    const uint8_t *end = p + len;
    while (p + 2 <= end && p + 2 + p[1] <= end) {
        uint8_t id = p[0], l = p[1];
        const uint8_t *b = p + 2;
        switch (id) {
        case 3:                                     // DS Parameter Set
            if (l >= 1) *ds = b[0];
            break;
        case 61:                                    // HT Operation: primary channel first
            if (l >= 1) *ht = b[0];
            break;
        case 37:                                    // CSA: mode, new channel, count
            if (l < 3) { out->flags |= MTK_CSA_F_BAD; break; }
            csa->seen = 1;
            csa->mode = b[0];
            csa->ch = b[1];
            csa->count = b[2];
            break;
        case 60:                                    // ECSA: mode, new operating class, new channel, count
            if (l < 4) { out->flags |= MTK_CSA_F_BAD; break; }
            ecsa->seen = 1;
            ecsa->mode = b[0];
            ecsa->op = b[1];
            ecsa->ch = b[2];
            ecsa->count = b[3];
            break;
        case 62:                                    // Secondary Channel Offset
            if (l < 1) { out->flags |= MTK_CSA_F_BAD; break; }
            out->flags |= MTK_CSA_F_SCO;
            out->sco = b[0];
            break;
        case 194:
            wide(b, l, out);
            break;
        case 196:
            wrapper(b, l, out);
            break;
        default:
            break;
        }
        p += 2 + l;
    }
    if (p != end) out->flags |= MTK_CSA_F_BAD;     // the last element claims more bytes than the frame has
}

int mtk_csa_parse(const uint8_t *ies, size_t len, struct mtk_csa *out) {
    struct mtk_csa z = {0};
    struct ann csa = {0}, ecsa = {0};
    uint8_t ds = 0, ht = 0;
    *out = z;
    if (!ies) return 0;
    walk(ies, len, out, &csa, &ecsa, &ds, &ht);
    out->cur_ch = ds ? ds : ht;
    if (csa.seen) out->flags |= MTK_CSA_F_CSA;
    if (ecsa.seen) out->flags |= MTK_CSA_F_ECSA;
    // both present: the extended one also names the operating class, so it is the more complete statement
    const struct ann *a = ecsa.seen ? &ecsa : csa.seen ? &csa : 0;
    if (!a) return 0;
    out->mode = a->mode;
    out->new_ch = a->ch;
    out->count = a->count;
    out->op_class = ecsa.seen ? ecsa.op : 0;
    return out->new_ch ? 1 : 0;
}

int mtk_csa_parse_action(const uint8_t *body, size_t len, struct mtk_csa *out) {
    struct mtk_csa z = {0};
    *out = z;
    if (!body || len < 2 || body[1] != 4) return 0;
    if (body[0] == 0) return mtk_csa_parse(body + 2, len - 2, out);      // Spectrum Management: the CSA element follows
    if (body[0] != 4 || len < 6) return 0;
    // Public ECSA: the four fields without an element header, then optional elements (Wide Bandwidth Channel Switch)
    mtk_csa_parse(body + 6, len - 6, out);
    out->flags |= MTK_CSA_F_ECSA;
    out->mode = body[2];
    out->op_class = body[3];
    out->new_ch = body[4];
    out->count = body[5];
    return out->new_ch ? 1 : 0;
}

int mtk_csa_action_frame(const uint8_t *f, size_t flen, const uint8_t mac[6], const uint8_t bssid[6], struct mtk_csa *out) {
    struct mtk_csa z = {0};
    *out = z;
    if (!f || flen < 26 || (f[0] & 0xfc) != 0xd0) return 0;     // management, subtype 13 (action)
    if (f[1] & 0x40) return 0;                                  // protected frames are not decrypted here
    if (!(f[4] & 1) && memcmp(f + 4, mac, 6)) return 0;         // to us or group addressed
    if (memcmp(f + 10, bssid, 6) || memcmp(f + 16, bssid, 6)) return 0;   // from the joined AP only
    return mtk_csa_parse_action(f + 24, flen - 24, out);
}

void mtk_chan_width(uint8_t ch, int ht40, uint8_t sco, int vht80, uint8_t max_bw, uint8_t *bw, uint8_t *center) {
    uint8_t b = 0, c = ch;
    if (ht40 && sco) {                              // 40 MHz: secondary above (1) or below
        b = 1;
        c = sco == 1 ? ch + 2 : ch - 2;
    }
    if (vht80 && ch > 14) {                         // 80 MHz (160 is used as 80)
        b = 2;
        c = ch >= 149 ? 155 : (uint8_t)(36 + ((ch - 36) / 16) * 16 + 6);
    }
    if (b > max_bw) {
        b = max_bw;
        c = ch;
        if (b == 1 && sco) c = sco == 1 ? ch + 2 : ch - 2;
        else b = 0;
    }
    *bw = b;
    *center = c;
}

// Global operating classes, IEEE 802.11-2020 Table E-4: band (1 = 2.4 GHz, 2 = 5 GHz), the secondary side of a 40 MHz
// class, 80 for the 80 / 160 / 80+80 classes. -1 for 6 GHz (131-137), 60 GHz and anything not in the table.
static int opclass_info(uint8_t op, uint8_t *band, uint8_t *sco, int *is80) {
    *sco = 0;
    *is80 = 0;
    switch (op) {
    case 81: case 82:
        *band = 1; return 0;
    case 83:
        *band = 1; *sco = 1; return 0;
    case 84:
        *band = 1; *sco = 3; return 0;
    case 115: case 118: case 121: case 124: case 125:
        *band = 2; return 0;
    case 116: case 119: case 122: case 126:
        *band = 2; *sco = 1; return 0;
    case 117: case 120: case 123: case 127:
        *band = 2; *sco = 3; return 0;
    case 128: case 129: case 130:
        *band = 2; *is80 = 1; return 0;
    default:
        return -1;
    }
}

// Secondary side of a 5 GHz 40 MHz pair (36/40, 44/48 ... 157/161): 1 above, 3 below, 0 outside 36-161 (165 has none)
static uint8_t pair_sco(uint8_t ch) {
    if (ch < 36 || ch > 161) return 0;
    uint8_t base = ch >= 149 ? 149 : 36;
    return ((ch - base) / 4) % 2 == 0 ? 1 : 3;
}

int mtk_csa_target(const struct mtk_csa *c, uint8_t cur_ch, uint8_t cur_bw, int ht, int vht, uint8_t max_bw,
                   uint8_t *bw, uint8_t *center) {
    uint8_t ch = c->new_ch, cur_band = cur_ch > 14 ? 2 : 1, band = 0, sco = 0, op_sco = 0;
    int op80 = 0, known = 0, wide80 = 0;
    if (!ch) return -1;
    if (c->op_class) {
        if (opclass_info(c->op_class, &band, &op_sco, &op80)) return -1;
    } else {
        band = ch > 14 ? 2 : 1;
    }
    if (band != cur_band || (band == 1) != (ch <= 14)) return -1;   // band change, or a number outside the band
    if (c->flags & MTK_CSA_F_SCO) { known = 1; sco = c->sco; }
    else if (c->op_class) { known = 1; sco = op_sco; }
    if (c->flags & MTK_CSA_F_WIDE) { known = 1; wide80 = c->wide_width >= 1; }
    else if (c->op_class) wide80 = op80;
    if (sco != 1 && sco != 3) sco = 0;              // 2 is reserved
    if (!known && band == 2 && cur_bw >= 1) {
        // the announcement says nothing about the width: keep it where the new primary has a 40 / 80 MHz block
        sco = pair_sco(ch);
        wide80 = cur_bw == 2;
    }
    if (band != 2 || !pair_sco(ch)) wide80 = 0;    // no 80 MHz block around 165 or on 2.4 GHz
    if (wide80 && !sco) sco = pair_sco(ch);         // the 40 MHz half that a 40 MHz cap keeps
    mtk_chan_width(ch, ht && sco, sco, vht && wide80, max_bw, bw, center);
    return 0;
}
