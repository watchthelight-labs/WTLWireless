// <wtl> project: wtlwireless | file: tests/mtk_pn_test.c | author: watchthelight </wtl>
// Host test for the replay counter slots (MtkPn.h): a group rekey with a late frame of the old key, a card that
// reports no usable key id, a rekey that reuses the id, and a new association.
#include "../src/core/MtkPn.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

static uint64_t pn[MTK_PN_SLOTS];
static unsigned replays;

// the driver's pnAccept
static int accept(int slot, uint64_t v) {
    if (v <= pn[slot]) { replays++; return 0; }
    pn[slot] = v;
    return 1;
}

static void seed(int first, uint64_t rsc) {
    for (int i = 0; i < 8; i++) pn[first + i] = rsc;
}

int main(void) {
    struct mtk_gkeys g;
    mtk_gkeys_reset(&g);
    memset(pn, 0, sizeof(pn));

    // pairwise frames never touch the group state
    CHECK(mtk_pn_slot(&g, 0, 5, 3) == 5 && mtk_pn_slot(&g, 0, 13, 0) == 5);
    CHECK(g.seen_cur == 0 && g.seen_odd == 0);

    // first group key: id 1, the AP is at PN 50000
    seed(mtk_gkeys_install(&g, 1, 1), 50000);
    CHECK(g.cur == 1 && !g.prev_valid);
    CHECK(mtk_pn_slot(&g, 1, 0, 1) == 16 && mtk_pn_slot(&g, 1, 7, 1) == 23);
    CHECK(accept(mtk_pn_slot(&g, 1, 0, 1), 50001));
    CHECK(!accept(mtk_pn_slot(&g, 1, 0, 1), 50001));             // a replay is still a replay
    CHECK(replays == 1);

    // rekey to id 2, PN starts over; then one late frame of key 1
    seed(mtk_gkeys_install(&g, 2, 0), 0);
    CHECK(g.cur == 2 && g.prev == 1 && g.prev_valid);
    CHECK(accept(mtk_pn_slot(&g, 1, 0, 2), 1));
    CHECK(accept(mtk_pn_slot(&g, 1, 0, 1), 50002));              // old key, its own counter
    CHECK(accept(mtk_pn_slot(&g, 1, 0, 2), 2));                  // the new key is not held back by it
    CHECK(accept(mtk_pn_slot(&g, 1, 0, 2), 3));
    CHECK(replays == 1 && g.seen_prev == 1);

    // rekey back to id 1: new key material, counter reseeded, id 2 is the old one now
    seed(mtk_gkeys_install(&g, 1, 0), 0);
    CHECK(g.cur == 1 && g.prev == 2 && g.prev_valid);
    CHECK(accept(mtk_pn_slot(&g, 1, 0, 1), 1));
    CHECK(accept(mtk_pn_slot(&g, 1, 0, 2), 4));
    CHECK(replays == 1);

    // a rekey that keeps the id: nothing of the old key can arrive, no previous key
    seed(mtk_gkeys_install(&g, 1, 0), 0);
    CHECK(g.cur == 1 && !g.prev_valid);

    // a card that reports id 0 for everything: filed under the current key, as the driver did before
    unsigned odd = g.seen_odd;
    CHECK(mtk_pn_slot(&g, 1, 3, 0) == 8 + 1 * 8 + 3);
    CHECK(g.seen_odd == odd + 1 && g.last_odd == 0);

    // new association: the previous key of the old one must not be trusted
    seed(mtk_gkeys_install(&g, 2, 0), 0);
    CHECK(g.prev_valid);
    mtk_gkeys_reset(&g);
    seed(mtk_gkeys_install(&g, 2, 1), 7);
    CHECK(g.cur == 2 && !g.prev_valid);
    CHECK(mtk_pn_slot(&g, 1, 0, 1) == 8 + 2 * 8);                // id 1 is unknown now: current key's slot
    CHECK(!accept(mtk_pn_slot(&g, 1, 0, 2), 7) && accept(mtk_pn_slot(&g, 1, 0, 2), 8));

    // every slot stays inside the array, whatever the card reports
    for (unsigned k = 0; k < 8; k++)
        for (unsigned t = 0; t < 16; t++) {
            int s = mtk_pn_slot(&g, 1, t, k);
            CHECK(s >= 8 && s < MTK_PN_SLOTS);
        }
    printf("mtk_pn_test ok\n");
    return 0;
}
