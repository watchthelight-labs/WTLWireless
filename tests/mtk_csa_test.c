// <wtl> project: wtlwireless | file: tests/mtk_csa_test.c | author: watchthelight </wtl>
// SPDX-License-Identifier: ISC
// Host tests for the channel switch parser and width rule (MtkCsa.c): element 37 only, 60 only, both, 37 + 194,
// the 196 wrapper, truncated and short elements, count 0, the two action frames, and the join width rule parseAp() used.

#include <stdio.h>
#include <string.h>
#include "../src/core/MtkCsa.h"

static int fails;
#define CHECK(name, cond) do { if (cond) printf("ok   %s\n", name); else { printf("FAIL %s\n", name); fails++; } } while (0)

static int width(uint8_t ch, int ht40, uint8_t sco, int vht80, uint8_t max, uint8_t wbw, uint8_t wc) {
    uint8_t bw = 0xee, c = 0xee;
    mtk_chan_width(ch, ht40, sco, vht80, max, &bw, &c);
    return bw == wbw && c == wc;
}

static int target(const struct mtk_csa *s, uint8_t cur, uint8_t curBw, uint8_t max, uint8_t wbw, uint8_t wc) {
    uint8_t bw = 0xee, c = 0xee;
    return mtk_csa_target(s, cur, curBw, 1, 1, max, &bw, &c) == 0 && bw == wbw && c == wc;
}

int main(void) {
    struct mtk_csa s;
    uint8_t bw, c;

    // the join rule, as parseAp() computed it inline (same inputs, same outputs)
    CHECK("width: 80 MHz block 36-48", width(36, 1, 1, 1, 2, 2, 42));
    CHECK("width: 80 MHz block 100-112", width(100, 1, 1, 1, 2, 2, 106));
    CHECK("width: 80 MHz block 149-161", width(161, 1, 3, 1, 2, 2, 155));
    CHECK("width: 2.4 GHz 40 below", width(6, 1, 3, 0, 2, 1, 4));
    CHECK("width: no 40 without ht40", width(6, 0, 3, 0, 2, 0, 6));
    CHECK("width: 80 capped at 40 keeps the side", width(36, 1, 1, 1, 1, 1, 38));
    CHECK("width: 80 capped at 40 without sco is 20", width(36, 0, 0, 1, 1, 0, 36));
    CHECK("width: cap 20", width(36, 1, 1, 1, 0, 0, 36));
    CHECK("width: no 80 on 2.4 GHz", width(6, 0, 0, 1, 2, 0, 6));

    static const uint8_t only37[] = {0, 0, 3, 1, 36, 37, 3, 0, 52, 5};
    CHECK("37 only: found", mtk_csa_parse(only37, sizeof(only37), &s) == 1);
    CHECK("37 only: fields", s.flags == MTK_CSA_F_CSA && s.new_ch == 52 && s.count == 5 && s.mode == 0 && s.op_class == 0 &&
                             s.cur_ch == 36);
    CHECK("37 only: keeps 80 MHz", target(&s, 36, 2, 2, 2, 58));
    CHECK("37 only: keeps 40 MHz (52/56 pair)", target(&s, 44, 1, 2, 1, 54));
    CHECK("37 only: legacy link stays 20", target(&s, 36, 0, 2, 0, 52));

    static const uint8_t only60[] = {3, 1, 36, 60, 4, 1, 128, 100, 3};
    CHECK("60 only: found", mtk_csa_parse(only60, sizeof(only60), &s) == 1);
    CHECK("60 only: fields", s.flags == MTK_CSA_F_ECSA && s.new_ch == 100 && s.op_class == 128 && s.mode == 1 && s.count == 3);
    CHECK("60 only: class 128 is 80 MHz", target(&s, 36, 0, 2, 2, 106));
    CHECK("60 only: class 128 capped at 40", target(&s, 36, 0, 1, 1, 102));

    static const uint8_t both[] = {37, 3, 0, 40, 9, 60, 4, 0, 115, 44, 7};
    CHECK("37 + 60: found", mtk_csa_parse(both, sizeof(both), &s) == 1);
    CHECK("37 + 60: the extended one wins", s.new_ch == 44 && s.count == 7 && s.op_class == 115 &&
                                            s.flags == (MTK_CSA_F_CSA | MTK_CSA_F_ECSA));
    CHECK("37 + 60: class 115 is 20 MHz", target(&s, 36, 2, 2, 0, 44));

    static const uint8_t wide[] = {37, 3, 0, 149, 2, 194, 3, 1, 155, 0};
    CHECK("37 + 194: found", mtk_csa_parse(wide, sizeof(wide), &s) == 1);
    CHECK("37 + 194: fields", (s.flags & MTK_CSA_F_WIDE) && s.wide_width == 1 && s.wide_seg0 == 155 && s.wide_seg1 == 0);
    CHECK("37 + 194: 80 MHz", target(&s, 36, 0, 2, 2, 155));
    CHECK("37 + 194: capped at 40 keeps the pair", target(&s, 36, 0, 1, 1, 151));

    static const uint8_t wrap[] = {37, 3, 0, 44, 1, 62, 1, 1, 196, 5, 194, 3, 0, 0, 0};
    CHECK("wrapper 196: found", mtk_csa_parse(wrap, sizeof(wrap), &s) == 1);
    CHECK("wrapper 196: wide and sco seen", (s.flags & MTK_CSA_F_WIDE) && (s.flags & MTK_CSA_F_SCO) && s.wide_width == 0 &&
                                            s.sco == 1 && !(s.flags & MTK_CSA_F_BAD));
    CHECK("wrapper 196: 40 MHz above", target(&s, 36, 2, 2, 1, 46));

    static const uint8_t wrapBad[] = {37, 3, 0, 44, 1, 196, 4, 194, 3, 0, 0};
    CHECK("wrapper 196: truncated subelement", mtk_csa_parse(wrapBad, sizeof(wrapBad), &s) == 1 && (s.flags & MTK_CSA_F_BAD) &&
                                               !(s.flags & MTK_CSA_F_WIDE));

    static const uint8_t trunc[] = {3, 1, 36, 37, 3, 0, 52};
    CHECK("truncated 37: none", mtk_csa_parse(trunc, sizeof(trunc), &s) == 0 && (s.flags & MTK_CSA_F_BAD) && s.cur_ch == 36);
    static const uint8_t shortBody[] = {37, 2, 0, 52, 60, 3, 0, 115, 52};
    CHECK("short 37 and 60 bodies: none", mtk_csa_parse(shortBody, sizeof(shortBody), &s) == 0 && (s.flags & MTK_CSA_F_BAD));
    static const uint8_t short194[] = {37, 3, 0, 52, 4, 194, 2, 1, 58};
    CHECK("short 194: announcement kept, width not", mtk_csa_parse(short194, sizeof(short194), &s) == 1 &&
                                                     (s.flags & MTK_CSA_F_BAD) && !(s.flags & MTK_CSA_F_WIDE));

    static const uint8_t count0[] = {37, 3, 1, 60, 0};
    CHECK("count 0: found", mtk_csa_parse(count0, sizeof(count0), &s) == 1 && s.count == 0 && s.mode == 1 && s.new_ch == 60);
    static const uint8_t ch0[] = {37, 3, 0, 0, 4};
    CHECK("channel 0: no announcement", mtk_csa_parse(ch0, sizeof(ch0), &s) == 0);

    static const uint8_t plain[] = {0, 4, 't', 'e', 's', 't', 1, 1, 0x8c, 61, 2, 100, 5};
    CHECK("withdrawn: none, AP channel from HT Operation", mtk_csa_parse(plain, sizeof(plain), &s) == 0 && s.cur_ch == 100);
    CHECK("no elements", mtk_csa_parse(NULL, 0, &s) == 0 && s.flags == 0);

    mtk_csa_parse(only37, sizeof(only37), &s);
    s.new_ch = 11;
    CHECK("2.4 GHz: 40 is not kept", target(&s, 6, 1, 2, 0, 11));
    s.new_ch = 165;
    CHECK("165: 80 is not kept", target(&s, 157, 2, 2, 0, 165));
    s.new_ch = 6;
    CHECK("band change: refused", mtk_csa_target(&s, 36, 2, 1, 1, 2, &bw, &c) == -1);
    s.new_ch = 37;
    s.op_class = 131;
    CHECK("6 GHz class: refused", mtk_csa_target(&s, 36, 2, 1, 1, 2, &bw, &c) == -1);
    s.op_class = 81;
    CHECK("number outside the class band: refused", mtk_csa_target(&s, 6, 0, 1, 1, 2, &bw, &c) == -1);
    s.op_class = 0;
    s.new_ch = 0;
    CHECK("no channel: refused", mtk_csa_target(&s, 36, 2, 1, 1, 2, &bw, &c) == -1);

    static const uint8_t act0[] = {0, 4, 37, 3, 1, 60, 4};
    CHECK("action CSA: found", mtk_csa_parse_action(act0, sizeof(act0), &s) == 1 && s.new_ch == 60 && s.mode == 1 && s.count == 4);
    static const uint8_t act4[] = {4, 4, 0, 115, 40, 8, 194, 3, 0, 0, 0};
    CHECK("action ECSA: found", mtk_csa_parse_action(act4, sizeof(act4), &s) == 1 && s.new_ch == 40 && s.op_class == 115 &&
                                s.count == 8 && (s.flags & MTK_CSA_F_ECSA) && (s.flags & MTK_CSA_F_WIDE));
    CHECK("action ECSA: 20 MHz", target(&s, 36, 2, 2, 0, 40));
    static const uint8_t act4short[] = {4, 4, 0, 115, 40};
    CHECK("action ECSA: short", mtk_csa_parse_action(act4short, sizeof(act4short), &s) == 0);
    static const uint8_t actBa[] = {3, 0, 1, 2, 3};
    CHECK("action block ack: ignored", mtk_csa_parse_action(actBa, sizeof(actBa), &s) == 0);
    static const uint8_t actOther[] = {0, 0, 37, 3, 0, 60, 4};
    CHECK("spectrum action other than 4: ignored", mtk_csa_parse_action(actOther, sizeof(actOther), &s) == 0);

    // whole frames: the two foreign CSA / ECSA frames recorded on 2026-11-26 (broadcast, new channel 157, count 15) and the
    // same bodies from the joined BSSID. addr1 ff.., addr2 = addr3 = transmitter.
    static const uint8_t me[6] = {2, 0, 0, 0, 0, 1}, ap[6] = {2, 0, 0, 0, 0, 0xa0}, other[6] = {2, 0, 0, 0, 0, 0xb0};
    static const uint8_t bodyCsa[] = {0, 4, 37, 3, 0, 157, 15};
    static const uint8_t bodyEcsa[] = {4, 4, 0, 128, 157, 15, 194, 3, 1, 155, 0};
    uint8_t fr[64];
    const uint8_t *bodies[2] = {bodyCsa, bodyEcsa};
    size_t blens[2] = {sizeof(bodyCsa), sizeof(bodyEcsa)};
    for (int i = 0; i < 2; i++) {
        const char *nm = i ? "ecsa" : "csa";
        char label[96];
        memset(fr, 0, sizeof(fr));
        fr[0] = 0xd0;
        memset(fr + 4, 0xff, 6);
        memcpy(fr + 10, other, 6);
        memcpy(fr + 16, other, 6);
        memcpy(fr + 24, bodies[i], blens[i]);
        size_t fl = 24 + blens[i];
        snprintf(label, sizeof(label), "frame %s: foreign ap, broadcast: ignored", nm);
        CHECK(label, mtk_csa_action_frame(fr, fl, me, ap, &s) == 0 && s.new_ch == 0);
        memcpy(fr + 10, ap, 6);                 // transmitter is ours, BSSID foreign
        snprintf(label, sizeof(label), "frame %s: addr2 joined, addr3 foreign: ignored", nm);
        CHECK(label, mtk_csa_action_frame(fr, fl, me, ap, &s) == 0);
        memcpy(fr + 10, other, 6);
        memcpy(fr + 16, ap, 6);
        snprintf(label, sizeof(label), "frame %s: addr3 joined, addr2 foreign: ignored", nm);
        CHECK(label, mtk_csa_action_frame(fr, fl, me, ap, &s) == 0);
        memcpy(fr + 10, ap, 6);
        snprintf(label, sizeof(label), "frame %s: joined bssid, broadcast: followed", nm);
        CHECK(label, mtk_csa_action_frame(fr, fl, me, ap, &s) == 1 && s.new_ch == 157 && s.count == 15);
        memcpy(fr + 4, me, 6);
        snprintf(label, sizeof(label), "frame %s: joined bssid, to us: followed", nm);
        CHECK(label, mtk_csa_action_frame(fr, fl, me, ap, &s) == 1);
        memcpy(fr + 4, other, 6);
        snprintf(label, sizeof(label), "frame %s: joined bssid, to another station: ignored", nm);
        CHECK(label, mtk_csa_action_frame(fr, fl, me, ap, &s) == 0);
        memset(fr + 4, 0xff, 6);
        fr[1] = 0x40;
        snprintf(label, sizeof(label), "frame %s: protected: ignored", nm);
        CHECK(label, mtk_csa_action_frame(fr, fl, me, ap, &s) == 0);
        fr[1] = 0;
        snprintf(label, sizeof(label), "frame %s: cut below the body: ignored", nm);
        CHECK(label, mtk_csa_action_frame(fr, 25, me, ap, &s) == 0);
        fr[0] = 0x80;
        snprintf(label, sizeof(label), "frame %s: beacon subtype: ignored", nm);
        CHECK(label, mtk_csa_action_frame(fr, fl, me, ap, &s) == 0);
    }

    printf("%s: %d failed\n", fails ? "FAIL" : "ok", fails);
    return fails ? 1 : 0;
}
