// <wtl> project: wtlwireless | file: src/core/MtkPn.h | author: watchthelight </wtl>
// CCMP replay counter slots. Pairwise: one per TID (0-7). Group: one per key id and TID (8-39), so a late frame of
// the old group key cannot raise the counter that frames of the new key are checked against (mt76 339bbc19).
// Plain C, no kernel headers: tests/mtk_pn_test.c builds it on the host.
#pragma once
#include <stdint.h>

#define MTK_PN_SLOTS 40

struct mtk_gkeys {
    uint8_t cur, prev, prev_valid;
    uint32_t seen_cur, seen_prev, seen_odd, last_odd;
};

static inline void mtk_gkeys_reset(struct mtk_gkeys *g) {
    g->cur = g->prev = g->prev_valid = 0;
    g->seen_cur = g->seen_prev = g->seen_odd = g->last_odd = 0;
}

// A group key with id kid was installed; returns its first slot (seed all 8 with the Key RSC).
static inline int mtk_gkeys_install(struct mtk_gkeys *g, unsigned kid, int first) {
    kid &= 3;
    if (first || kid == g->cur) g->prev_valid = 0;      // same id: the card's slot was overwritten, no old frames left
    else { g->prev = g->cur; g->prev_valid = 1; }
    g->cur = (uint8_t)kid;
    return 8 + (int)kid * 8;
}

// Slot for a decrypted CCMP frame. rxd_kid is the key id the card reports (RXD1 bits 22:21). An id that is neither
// the current nor the previous group key is filed under the current one, which is what the driver did before.
static inline int mtk_pn_slot(struct mtk_gkeys *g, int group, unsigned tid, unsigned rxd_kid) {
    if (!group) return (int)(tid & 7);
    unsigned k = g->cur;
    rxd_kid &= 3;
    if (rxd_kid == g->cur) g->seen_cur++;
    else if (g->prev_valid && rxd_kid == g->prev) { g->seen_prev++; k = g->prev; }
    else { g->seen_odd++; g->last_odd = rxd_kid; }
    return 8 + (int)k * 8 + (int)(tid & 7);
}
