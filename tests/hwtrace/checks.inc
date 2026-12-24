// <wtl> project: wtlwireless | file: tests/hwtrace/checks.inc | author: watchthelight </wtl>
// Unit checks on the live core (hwtrace --checks). They run while the fake AP link is up (checksLinked) and right
// after the disconnect (checksLeft), and write CHECK ok / CHECK FAIL lines into the trace. run.sh fails on any FAIL.
// Every check that guards a fixed defect has a quiet twin (a frame or value that must change nothing).

static bool g_checks = false;
static int g_checkOk = 0, g_checkBad = 0;

static void check(bool ok, const char *what) {
    hw_trace("CHECK %s %s", ok ? "ok" : "FAIL", what);
    if (ok) g_checkOk++; else g_checkBad++;
}

// ---- TX status (PKT_TYPE_TXS): 16 byte header, 48 byte records (mt7925_rx_check, MT_TXS_HDR_SIZE 4, MT_TXS_SIZE 12 dwords)
namespace {
constexpr uint32_t kApWcid = 1;                  // AP_WCID in MtkJoin.cpp
struct TxsRec {
    uint32_t wcid = kApWcid, pid = 3, mode = 4, nss = 1, mcs = 9, bw = 2, fmt = 0, seq = 0, count = 0, ackErr = 0;
    bool stbc = false;
};
struct TxsPkt {
    std::vector<uint8_t> b;
    TxsPkt() : b(16, 0) {}
    TxsPkt &add(const TxsRec &r) {
        uint32_t w[12] = {};
        w[0] = (r.mcs & 0x3f) | (r.mode << 6) | (r.nss << 10) | (r.fmt << 23) | (r.ackErr << 16) | (r.bw << 29);
        w[1] = (r.seq << 20) | 0x14;               // SEQNO, TX power 20 dBm
        w[2] = (r.wcid << 16) | 100;               // WCID, TX_DELAY
        w[3] = (r.pid << 24) | (r.stbc ? 1u << 7 : 0);
        w[5] = r.fmt == 0 ? (r.count << 25) : (r.count << 24);
        size_t at = b.size();
        b.resize(at + 48);
        for (int i = 0; i < 12; i++) memcpy(&b[at + 4 * i], &w[i], 4);
        return *this;
    }
};
void feedTxs(Core *d, const TxsPkt &p) { d->txStatus(p.b.data(), (uint32_t)p.b.size()); }
}

// ---- EDCA_UPDATE (mt7925_mcu_set_tx): four TLVs, the queue byte is the access class index BE 0, BK 1, VI 2, VO 3
namespace {
struct Edca { int queue; int aifs, ecwMin, ecwMax, txop; };
bool edcaOf(int queue, Edca *out) {
    auto it = g_model->lastUni.find(0x04);
    if (it == g_model->lastUni.end() || it->second.size() != 4 + 4 * 12) return false;
    for (int i = 0; i < 4; i++) {
        const uint8_t *t = &it->second[4 + 12 * i];
        if (t[4] != queue) continue;
        *out = { t[4], t[10], t[6], t[7], t[8] | (t[9] << 8) };
        return true;
    }
    return false;
}
bool edcaIs(int queue, int aifs, int ecwMin, int ecwMax, int txop) {
    Edca e;
    return edcaOf(queue, &e) && e.aifs == aifs && e.ecwMin == ecwMin && e.ecwMax == ecwMax && e.txop == txop;
}
}

static void checksEdca(Core *d) {
    // the fake AP's WMM element (BE 3 4/10 0, BK 7 4/10 0, VI 2 3/4 94, VO 2 2/3 47) as sent with the join
    check(edcaIs(0, 3, 4, 10, 0) && edcaIs(1, 7, 4, 10, 0) && edcaIs(2, 2, 3, 4, 94) && edcaIs(3, 2, 2, 3, 47),
          "edca: the AP's parameters go to the queue of their access class");
    // an element with a different value for every class, in the order BK, BE, VO, VI to see that the ACI picks the queue
    uint8_t ie[] = { 0xdd, 0x18, 0x00, 0x50, 0xf2, 0x02, 0x01, 0x01, 0x80, 0x00,
                     0x25, 0x95, 0x11, 0x00,       // ACI 1 (BK): aifs 5, ecw 5/9, txop 17
                     0x04, 0x86, 0x22, 0x00,       // ACI 0 (BE): aifs 4, ecw 6/8, txop 34
                     0x66, 0x74, 0x33, 0x00,       // ACI 3 (VO): aifs 6, ecw 4/7, txop 51
                     0x4a, 0x63, 0x44, 0x00 };     // ACI 2 (VI): aifs 10, ecw 3/6, txop 68
    uint8_t save[512];
    uint32_t saveLen = d->tgtIeLen;
    memcpy(save, d->tgtIe, sizeof(save));
    memcpy(d->tgtIe, ie, sizeof(ie));
    d->tgtIeLen = sizeof(ie);
    d->edca();
    check(edcaIs(0, 4, 6, 8, 34) && edcaIs(1, 5, 5, 9, 17) && edcaIs(2, 10, 3, 6, 68) && edcaIs(3, 6, 4, 7, 51),
          "edca: every class of a WMM element lands on its own queue");
    // quiet twin: no WMM element, the station defaults in the same queue order
    d->tgtIeLen = 0;
    d->edca();
    check(edcaIs(0, 3, 4, 10, 0) && edcaIs(1, 7, 4, 10, 0) && edcaIs(2, 2, 3, 4, 94) && edcaIs(3, 2, 2, 3, 47),
          "edca: the defaults without a WMM element");
    memcpy(d->tgtIe, save, sizeof(save));
    d->tgtIeLen = saveLen;
}

// ---- group replay counters per key id (MtkPn.h through secInstallService and pnAccept)
static void checksGroupKeys(Core *d) {
    auto install = [&](uint8_t id, uint64_t rsc) {
        d->pendingGtkSet = true;
        d->pendingGtkId = id;
        d->pendingGtkLen = 16;
        for (int i = 0; i < 6; i++) d->pendingGtkRsc[i] = (uint8_t)(rsc >> (8 * i));
        d->secInstallService();
    };
    auto accept = [&](int group, unsigned tid, unsigned kid, uint64_t pn) {
        return d->pnAccept(mtk_pn_slot(&d->gkeys, group, tid, kid), pn);
    };
    d->secReset();                                // a new association: no group key yet
    install(1, 50000);
    bool a = accept(1, 0, 1, 50001);
    bool b = !accept(1, 0, 1, 50001);             // a replay is still a replay
    install(2, 0);                                // the AP rekeys, its counter starts over
    bool c = accept(1, 0, 2, 1);
    bool e = accept(1, 0, 1, 50002);              // a late frame of the old key does not raise the new key's counter
    bool f = accept(1, 0, 2, 2);
    check(a && b && c && e && f, "gtk: a late frame of the old key does not hold back the new key");
    // quiet twin: the pairwise counters and the other TIDs are not touched by the group rekey
    check(accept(0, 0, 1, 5) && accept(1, 3, 2, 1), "gtk: pairwise and other TIDs keep their own counters");
    d->secReset();
}

// ---- the key id and the Key RSC of the group replay counters, from the receive descriptors up to the counter itself
// A protected group data frame, as the card hands it over: RXD1 group 1 (the PN) and the key id in bits 22:21, SEC_MODE 4.
// translated = the firmware made it an 802.3 frame (RXD2 HDR_TRANS).
static void rxGroupFrame(Core *d, unsigned kid, uint64_t pn, bool translated) {
    uint8_t p[48 + 24 + 8 + 8] = {};
    uint32_t rxd1 = (1u << 16) | (kid << 21);
    uint32_t rxd2 = 4u << 16;
    uint8_t *f = p + 48;
    uint32_t flen;
    if (translated) {
        rxd2 |= 1u << 7;
        memset(f, 0xff, 6);                            // DA: broadcast
        f[6] = 0x02; f[7] = 0x11; f[8] = 0x22; f[9] = 0x33; f[10] = 0x44; f[11] = 0x55;   // SA: not us
        f[12] = 0x08; f[13] = 0x00;
        flen = 14 + 20;
    } else {
        f[0] = 0x08; f[1] = 0x42;                      // data, FromDS, protected
        memset(f + 4, 0xff, 6);
        memcpy(f + 10, d->tgtBssid, 6);
        f[16] = 0x02; f[17] = 0x11; f[18] = 0x22; f[19] = 0x33; f[20] = 0x44; f[21] = 0x55;
        memcpy(f + 24, "\xaa\xaa\x03\x00\x00\x00\x08\x00", 8);
        flen = 24 + 8 + 4;
    }
    for (int i = 0; i < 6; i++) p[32 + i] = (uint8_t)(pn >> (8 * i));
    memcpy(p + 4, &rxd1, 4);
    memcpy(p + 8, &rxd2, 4);
    uint32_t len = 48 + flen;
    memcpy(p, &len, 4);
    d->rxCtrl |= 1u << 30;                             // LAST_SEC0
    d->rxFrame(p, len);
}

static void checksGroupRx(Core *d) {
    bool po = d->portOpen, rsn = d->tgtRsn;
    uint8_t tg = d->tgtGroup;
    d->portOpen = true;
    d->tgtRsn = true;
    d->tgtGroup = 4;
    auto install = [&](uint8_t id, uint64_t rsc) {
        d->pendingGtkSet = true;
        d->pendingGtkId = id;
        d->pendingGtkLen = 16;
        for (int i = 0; i < 6; i++) d->pendingGtkRsc[i] = (uint8_t)(rsc >> (8 * i));
        d->secInstallService();
    };
    d->secReset();
    for (int i = 8; i < MTK_PN_SLOTS; i++) d->rxPn[i] = 0;
    install(1, 50000);                                 // the first group key: its counters start at its Key RSC
    bool seeded = true;
    for (int i = 0; i < 8; i++) seeded = seeded && d->rxPn[16 + i] == 50000 && d->rxPn[8 + i] == 0 && d->rxPn[24 + i] == 0;
    check(seeded, "gtk: the counters of a new key start at its Key RSC, those of the other ids are left alone");
    install(2, 0);                                     // the AP rekeys: id 2 is current, id 1 the previous key
    check(d->rxPn[16] == 50000 && d->rxPn[24] == 0, "gtk: a rekey seeds only the new key's counters");
    // the key id in RXD1 bits 22:21 decides which counter set a frame is filed under; the delivery itself (mbufs) is not run here
    for (int translated = 0; translated < 2; translated++) {
        const char *how = translated ? "translated" : "802.11";
        char msg[160];
        mtk_gkeys &g = d->gkeys;
        uint32_t cur = g.seen_cur, prev = g.seen_prev, odd = g.seen_odd;
        rxGroupFrame(d, 2, 10, translated);
        snprintf(msg, sizeof(msg), "gtk rx (%s): key id 2 in the descriptor is the current key", how);
        check(g.seen_cur == cur + 1 && g.seen_prev == prev && g.seen_odd == odd, msg);   // quiet twin
        rxGroupFrame(d, 1, 10, translated);
        snprintf(msg, sizeof(msg), "gtk rx (%s): key id 1 in the descriptor is the previous key", how);
        check(g.seen_cur == cur + 1 && g.seen_prev == prev + 1 && g.seen_odd == odd, msg);
        rxGroupFrame(d, 3, 10, translated);
        snprintf(msg, sizeof(msg), "gtk rx (%s): key id 3 in the descriptor is neither, and is counted as such", how);
        check(g.seen_odd == odd + 1 && g.last_odd == 3 && g.seen_cur == cur + 1 && g.seen_prev == prev + 1, msg);
        rxGroupFrame(d, 0, 10, translated);
        snprintf(msg, sizeof(msg), "gtk rx (%s): key id 0 in the descriptor is neither", how);
        check(g.seen_odd == odd + 2 && g.last_odd == 0, msg);
    }
    d->secReset();
    d->portOpen = po;
    d->tgtRsn = rsn;
    d->tgtGroup = tg;
}

// ---- AP channel switch and beacon loss (boot-arg mtkcsa=1): the decisions of csaNote, csaService and the tick.
// The announcement parser has its own test (tests/native); here the state machine runs on the live core.
static void checksCsa(Core *d) {
    bool on = d->csaOn;
    check(d->joinState == 5, "csa: the checks run on a joined link");
    // a channel of the domain that the width rule can follow from where we are
    uint8_t to = 0, list[48];
    uint32_t n2, n = d->domainChannels(list, nullptr, &n2);
    for (uint32_t i = 0; i < n && !to; i++) {
        mtk_csa t;
        memset(&t, 0, sizeof(t));
        t.flags = MTK_CSA_F_CSA;
        t.new_ch = list[i];
        uint8_t bw, center;
        if (list[i] != d->tgtCh && mtk_csa_target(&t, d->tgtCh, d->chBw, d->apHt, d->apVht, d->maxBw, &bw, &center) == 0) to = list[i];
    }
    check(to != 0, "csa: a followable channel was found for the checks");
    mtk_csa a;
    memset(&a, 0, sizeof(a));
    a.flags = MTK_CSA_F_CSA;
    a.new_ch = to;
    a.count = 0;
    a.cur_ch = d->tgtCh;
    mtk_csa none;
    memset(&none, 0, sizeof(none));
    none.cur_ch = d->tgtCh;

    uint32_t seen = d->csaSeen, cancel = d->csaCancel, fail = d->csaFail;
    d->csaOn = false;
    d->csaNote(a, true, false);
    check(d->csaState == 0 && d->csaSeen == seen, "csa: an announcement is ignored while mtkcsa is off");    // quiet twin
    d->csaOn = true;
    d->csaNote(a, true, false);
    check(d->csaState == 1 && d->csaCh == to && d->csaSeen == seen + 1, "csa: an announcement of a followable channel is recorded");
    d->csaNote(a, true, false);
    check(d->csaState == 1 && d->csaSeen == seen + 1, "csa: the same announcement again is not a second one");   // quiet twin
    mtk_csa cut = none;
    cut.flags = MTK_CSA_F_BAD;
    d->csaNote(cut, false, false);
    check(d->csaState == 1 && d->csaCancel == cancel, "csa: a cut-off frame does not withdraw the announcement");   // quiet twin
    d->csaNote(none, false, false);
    check(d->csaState == 0 && d->csaCancel == cancel + 1, "csa: a beacon on our channel without the announcement withdraws it");
    d->csaNote(none, false, false);
    check(d->csaCancel == cancel + 1, "csa: a beacon without an announcement changes nothing when none is pending");   // quiet twin
    mtk_csa own = a;
    own.new_ch = d->tgtCh;
    d->csaNote(own, true, false);
    check(d->csaState == 0 && d->csaSeen == seen + 1, "csa: an announcement of our own channel is not followed");
    uint8_t js = d->joinState;
    d->joinState = 4;
    d->csaNote(a, true, false);
    check(d->csaState == 0, "csa: no announcement is taken before the link is up");
    d->joinState = js;
    d->csaState = 2;                                  // a switch that runs: a new announcement does not disturb it
    d->csaNote(a, true, false);
    check(d->csaSeen == seen + 1 && d->csaState == 2, "csa: an announcement while the switch runs is ignored");
    d->csaStop();

    // a target the card cannot follow (another band) is recorded, and the service ends it by a rejoin at the switch time
    mtk_csa far = a;
    far.new_ch = d->tgtCh > 14 ? 6 : 36;
    d->csaNote(far, true, false);
    check(d->csaState == 1 && !d->csaOk, "csa: a target on another band is recorded as not followable");
    d->csaAt = d->ticks + 5000;
    d->csaService();
    check(d->csaState == 1 && d->csaFail == fail, "csa: the service waits for the switch time");       // quiet twin
    d->csaAt = d->ticks;
    d->csaService();
    check(d->csaState == 0 && d->csaFail == fail + 1 && d->deauthPending, "csa: a target that cannot be followed ends in a rejoin");
    d->deauthPending = false;
    d->csaNote(a, true, false);                       // followable, but the radio is held by another ROC
    d->csaAt = d->ticks;
    d->rocHeld = true;
    d->csaService();
    check(d->csaState == 0 && d->csaFail == fail + 2 && d->deauthPending && !d->rocHeld, "csa: a busy ROC ends in a rejoin and is released");
    d->deauthPending = false;
    d->csaNote(a, true, false);
    d->joinState = 4;                                 // the link went away under the pending switch
    d->csaService();
    check(d->csaState == 0 && d->csaCancel == cancel + 2, "csa: a switch pending when the link ends is dropped");
    d->joinState = js;

    // beacon loss: the firmware's event ends the link only when no beacon of the AP was heard in the next 3 s
    auto lossEvent = [&]() {
        uint8_t ev[64] = {};
        ev[36] = 0x0c;                                // MCU_UNI_EVENT_BSS_BEACON_LOSS
        ev[38] = 1u << 2;                             // unsolicited
        ev[52] = 4;                                   // reason
        d->noteEvent(ev, 54);
    };
    uint32_t loss = d->csaBcnLoss, held = d->csaBcnLossHeld;
    d->csaOn = false;
    lossEvent();
    check(d->csaBcnLoss == loss && !d->csaBcnLossAt, "csa: the loss event is not looked at while mtkcsa is off");    // quiet twin
    d->csaOn = true;
    d->csaNote(a, true, false);
    lossEvent();
    check(d->csaBcnLoss == loss + 1 && !d->csaBcnLossAt, "csa: a loss event while a switch is pending is counted and not judged");
    d->csaStop();
    lossEvent();
    check(d->csaBcnLoss == loss + 2 && d->csaBcnLossAt != 0, "csa: a loss event on a joined link starts the 3 s wait");
    d->csaBcnLossAt = d->ticks - 3000 ? d->ticks - 3000 : 1;
    d->csaLastBcn = d->csaBcnLossAt + 1;              // a beacon of the AP came in after the event
    d->tick();
    check(d->csaBcnLossHeld == held + 1 && d->joinState == 5 && !d->deauthPending && !d->csaBcnLossAt,
          "csa: a loss event with beacons still arriving keeps the link");
    lossEvent();
    d->csaBcnLossAt = d->ticks - 2998 ? d->ticks - 2998 : 1;
    d->csaLastBcn = d->csaBcnLossAt - 1;
    d->tick();
    check(d->csaBcnLossAt != 0 && d->joinState == 5, "csa: the wait is not over before 3 s");                       // quiet twin
    d->csaBcnLossAt = d->ticks - 3000 ? d->ticks - 3000 : 1;
    d->csaLastBcn = d->csaBcnLossAt - 1;              // no beacon since the event
    d->tick();
    check(d->csaBcnLossHeld == held + 1 && d->joinState != 5 && d->lastResult == MTK_JOIN_AP_LEFT, "csa: a loss we hear too ends the link");
    d->csaOn = on;
}

// W6 pass: once per connection, and only for traffic that connection carried
static int w6Steps() {
    int n = 0;
    const std::string &t = hw_trace_text();
    for (size_t at = t.find("W6 pass"); at != std::string::npos; at = t.find("W6 pass", at + 1)) n++;
    return n;
}

static void checksW6Pass(Core *d) {
    d->ifEnabled = true;
    int n0 = w6Steps();
    d->tick();
    check(!d->w6Pass && w6Steps() == n0, "w6: no pass step before traffic goes both ways");   // quiet twin
    d->rxPackets++;
    d->tick();
    check(!d->w6Pass, "w6: receive alone is not a pass");
    d->txPackets++;
    d->tick();
    check(d->w6Pass && w6Steps() == n0 + 1, "w6: traffic both ways passes once");
    d->tick();
    check(w6Steps() == n0 + 1, "w6: the pass step is logged once per connection");
}

// the join matcher: an auth or association response needs its fixed fields (30 bytes)
static void checksJoinFrames(Core *d) {
    uint8_t fr[32 + 40];
    auto make = [&](uint32_t flen) {
        memset(fr, 0, sizeof(fr));
        fr[32] = 0xb0;
        memcpy(fr + 32 + 4, d->mac, 6);
        memcpy(fr + 32 + 10, d->tgtBssid, 6);
        d->wantFc = 0xb0;
        d->mgmtLen = 0;
        d->noteMgmt(fr, 32 + flen);
    };
    make(24);
    check(d->mgmtLen == 0, "join: a 24 byte auth frame is not taken");
    make(29);
    check(d->mgmtLen == 0, "join: a 29 byte auth frame is not taken");
    make(30);
    check(d->mgmtLen == 30, "join: a full auth frame is taken");
    d->wantFc = 0;
    d->mgmtLen = 0;
}

// txMgmt returns false only when it queued nothing
static void checksTxMgmt(Core *d) {
    uint8_t f[26] = {0xc0};
    uint32_t head0 = d->txData.head;
    check(d->txMgmt(f, 26, 12) && d->txData.head != head0, "txmgmt: a frame the engine takes is queued and reported");   // quiet twin
    uint32_t glo = g_model->regs[0xd4208];
    g_model->regs[0xd4208] = glo & ~1u;          // TX DMA off: the descriptor waits in the ring
    head0 = d->txData.head;
    bool rc = d->txMgmt(f, 26, 12);
    check(d->txData.head != head0 && rc, "txmgmt: a frame that is queued but not yet fetched is still reported as sent");
    g_model->regs[0xd4208] = glo;
    d->txMgmt(f, 26, 12);                        // the engine catches up
    check(!d->txMgmt(f, 10, 12), "txmgmt: a frame that is too short is not queued");
}

// rxPoll: the length comes from a descriptor the device wrote
static void checksRxPoll(Core *d) {
    MtkRing &r = d->rxData;
    volatile uint32_t *dsc = d->desc(r, r.tail);
    uint32_t keep = dsc[1], len = 0;
    dsc[1] = (1u << 31) | (100u << 16);
    check(d->rxPoll(r, &len) && len == 100, "rxpoll: a length inside the buffer is kept");        // quiet twin
    dsc[1] = (1u << 31) | (0x3fffu << 16);
    check(d->rxPoll(r, &len) && len == r.bufSize, "rxpoll: a length beyond the buffer is cut to the buffer");
    dsc[1] = keep;
}

// does the core give its ops table to a front end now?
static bool opsOffered(Core *d) {
    const mtk_core_ops_v6 *ops = nullptr;
    void *ctx = nullptr;
    const OSSymbol *sym = OSSymbol::withCString(MTK_CORE_OPS_V6);
    return d->callPlatformFunction(sym, false, &ops, &ctx, nullptr, nullptr) == kIOReturnSuccess && ops;
}

// a core whose bring-up failed offers no ops table
static void checksOpsGate(Core *d) {
    const mtk_core_ops_v6 *ops = nullptr;
    void *ctx = nullptr;
    const OSSymbol *sym = OSSymbol::withCString(MTK_CORE_OPS_V6);
    check(d->coreReady && d->callPlatformFunction(sym, false, &ops, &ctx, nullptr, nullptr) == kIOReturnSuccess && ops && ctx == d,
          "ops: a core that came up gives out its table");                                        // quiet twin
    d->coreReady = false;
    ops = nullptr;
    check(d->callPlatformFunction(sym, false, &ops, &ctx, nullptr, nullptr) == kIOReturnNotReady && !ops,
          "ops: a core whose bring-up failed gives out no table");
    d->coreReady = true;
}

// a BlockAckReq has 20 bytes (24 when the length counts the FCS): both reach the reorder code
static void checksBar(Core *d) {
    auto bar = [&](uint32_t flen, const uint8_t *ra) {
        uint8_t p[32 + 24] = {};
        *(uint32_t *)p = 32 + flen;                   // RXD0 total length
        d->rxCtrl |= 1u << 30;                   // LAST_SEC0
        p[32] = 0x84;                            // control, BlockAckReq
        memcpy(p + 32 + 4, ra, 6);
        memcpy(p + 32 + 10, d->tgtBssid, 6);
        d->rxFrame(p, 32 + flen);
    };
    uint32_t b0 = d->barRx, bad0 = d->rxBad;
    bar(20, d->mac);
    check(d->barRx == b0 + 1 && d->rxBad == bad0, "bar: a 20 byte BlockAckReq reaches the reorder code");
    bar(24, d->mac);
    check(d->barRx == b0 + 2, "bar: a 24 byte BlockAckReq reaches it as well");                      // quiet twin
    uint8_t other[6] = {2, 3, 4, 5, 6, 7};
    bar(20, other);
    check(d->barRx == b0 + 2, "bar: a BlockAckReq for another station is not ours");
    uint8_t s[32 + 16] = {};
    *(uint32_t *)s = 32 + 16;
    s[32] = 0x08;                                 // a data frame of 16 bytes is still bad
    bad0 = d->rxBad;
    d->rxFrame(s, 32 + 16);
    check(d->rxBad == bad0 + 1, "bar: a short data frame is still counted bad");
    uint8_t k[32 + 14] = {};
    *(uint32_t *)k = 32 + 14;
    k[32] = 0xd4;                                 // control, ACK: under 20 bytes (the 20 byte BlockAckReq above is the good case)
    bad0 = d->rxBad;
    d->rxFrame(k, 32 + 14);
    check(d->rxBad == bad0 + 1, "bar: a control frame under 20 bytes is counted bad");
}

// a QoS data frame cut off after its 24 byte header has no QoS control to read
static void checksQosCut(Core *d) {
    uint8_t p[32 + 40] = {};
    p[32] = 0x88;                                 // data, QoS
    p[33] = 0x02;                                 // FromDS
    memcpy(p + 32 + 4, d->mac, 6);
    memcpy(p + 32 + 10, d->tgtBssid, 6);
    p[32 + 24] = 0x80;                            // stale bytes behind the frame: the A-MSDU bit
    *(uint32_t *)p = 32 + 24;
    d->rxCtrl |= 1u << 30;
    uint32_t am0 = d->rxAmsdu, bad0 = d->rxBad;
    d->rxFrame(p, 32 + 24);
    check(d->rxAmsdu == am0 && d->rxBad == bad0 + 1, "rx: a QoS frame cut after the header is bad, its stale byte is not read");
    p[32 + 24] = 0x80;                            // the same byte inside a complete frame is an A-MSDU (quiet twin)
    *(uint32_t *)p = 32 + 26 + 8;
    d->rxFrame(p, 32 + 26 + 8);
    check(d->rxAmsdu == am0 + 1, "rx: the A-MSDU bit of a complete QoS frame is still seen");
}

// STA_REC_PHY of the AP: the A-MPDU byte has a two bit length exponent and the spacing above it. The exponent of a VHT access
// point goes up to 7 and must not reach the spacing (mt76 masks it with IEEE80211_HT_AMPDU_PARM_FACTOR).
static void checksAmpdu(Core *d) {
    bool ht = d->htActive, vht = d->vhtActive;
    uint8_t am = d->apAmpdu;
    uint32_t cap = d->apVhtCap;
    auto phy = [&](uint32_t vhtExp, uint8_t spacing) {
        d->htActive = d->vhtActive = true;
        d->apAmpdu = (uint8_t)(3 | (spacing << 2));
        d->apVhtCap = (cap & ~(7u << 23)) | (vhtExp << 23);
        d->staRec(2, false, d->aid);
        const std::vector<uint8_t> &v = g_model->lastUni[0x03];
        for (size_t o = 8; o + 4 <= v.size(); o += (size_t)(v[o + 2] | v[o + 3] << 8)) {
            if ((v[o] | v[o + 1] << 8) == 0x15) return v[o + 7] | v[o + 10] << 8;
            if (!(v[o + 2] | v[o + 3] << 8)) break;
        }
        return -1;
    };
    check(phy(7, 4) == (3 | 4 << 2 | 7 << 8), "ampdu: a VHT length exponent of 7 leaves the spacing (2 us) alone");
    check(phy(7, 5) == (3 | 5 << 2 | 7 << 8), "ampdu: the usual exponent 7 with 4 us is unchanged");          // quiet twin
    check(phy(0, 4) == (3 | 4 << 2 | 3 << 8), "ampdu: without a longer VHT exponent the HT value is sent");    // quiet twin
    d->htActive = ht; d->vhtActive = vht; d->apAmpdu = am; d->apVhtCap = cap;
    d->staRec(2, false, d->aid);
}

// key material does not stay in the DMA memory: the slot of a station record is wiped once the firmware has answered,
// and every block is wiped before it goes back to the system
static void checksKeyWipe(Core *d) {
    uint8_t pl[64];
    memset(pl, 0xa7, sizeof(pl));
    auto left = [&] {
        uint32_t n = 0;
        for (uint32_t i = 0; i < d->txMcu.n * d->txMcu.bufSize; i++) n += d->txMcu.bufs.va[i] == 0xa7;
        return n;
    };
    uint32_t before = left();
    check(d->uniCmd(0x03, pl, sizeof(pl), false, nullptr, 0, nullptr) == 0 && g_model->lastUni[0x03] == std::vector<uint8_t>(pl, pl + sizeof(pl)),
          "keys: the station record reaches the firmware whole");                                  // quiet twin
    check(left() < before + 32, "keys: a station record does not stay in the command ring");
    MtkDmaMem m;
    check(m.alloc(4096, nullptr) == 0, "keys: a DMA block for the test");
    IOBufferMemoryDescriptor *keep = m.bmd;
    keep->retain();                              // the memory outlives free(), so it can be looked at
    memset(m.va, 0xa7, 4096);
    const uint8_t *va = m.va;
    m.free();
    uint32_t n = 0;
    for (uint32_t i = 0; i < 4096; i++) n += va[i] != 0;
    check(n == 0, "keys: a DMA block is wiped before it is given back");
    keep->release();
}

// a new country: sent when no scan runs, sent again when the firmware did not take it
static void checksCountry(Core *d) {
    bool sr = d->scanRunning, sd = d->scanDone;
    uint32_t sa = d->scanStartedAt;
    auto sent = [&] { auto it = g_model->lastUni.find(0x15); return it == g_model->lastUni.end() ? std::string() : std::string(it->second.begin(), it->second.begin() + 2); };
    d->scanStartedAt = 1; d->scanDone = false; d->scanRunning = true;
    Core::opSetCountry(d, "FR");
    d->countryService();
    check(d->countryPending && sent() != "FR", "country: waits while a scan runs");               // quiet twin
    d->scanRunning = false;                      // the scan ended without its SCAN_DONE (timeout, refused request, reload)
    d->countryService();
    check(!d->countryPending && sent() == "FR", "country: does not wait for a scan that ended without SCAN_DONE");
    d->scanDone = true;

    uint32_t size = d->txMcu.bufSize;
    d->txMcu.bufSize = 0;                        // no command reaches the firmware
    Core::opSetCountry(d, "IT");
    d->countryService();
    check(d->countryPending && sent() == "FR", "country: a failed domain command is not the end of the request");
    d->txMcu.bufSize = size;
    d->countryService();
    check(!d->countryPending && sent() == "IT", "country: the next try sends it");
    d->txMcu.bufSize = 0;
    Core::opSetCountry(d, "FR");
    for (int i = 0; i < 10; i++) d->countryService();
    check(!d->countryPending, "country: the tries end");
    d->txMcu.bufSize = size;
    Core::opSetCountry(d, "FR");
    d->countryService();
    check(sent() == "FR", "country: the same request after a failure is sent, not taken as done");
    g_model->lastUni.erase(0x15);
    Core::opSetCountry(d, "FR");
    d->countryService();
    check(sent().empty(), "country: the country in force is not sent again");                     // quiet twin
    Core::opSetCountry(d, "US");
    d->countryService();
    d->scanRunning = sr; d->scanDone = sd; d->scanStartedAt = sa;
}

static void checksLinked(Core *d) {
    checksAmpdu(d);
    checksKeyWipe(d);
    checksQosCut(d);
    checksBar(d);
    checksOpsGate(d);
    checksRxPoll(d);
    checksTxMgmt(d);
    checksJoinFrames(d);
    checksW6Pass(d);
    for (int i = 0; i < 4; i++) d->txBaRequest();            // four unanswered ADDBA requests on this link
    check(d->txBaRequests >= 4 && d->txBaTries == 4, "ba: four requests on a link use up that link's attempts");
    check(!d->baMayAsk(), "ba: a fifth request on the same link is not allowed");
    checksEdca(d);
    checksGroupKeys(d);
    checksGroupRx(d);
    // two records of the AP in one packet are both counted (a Connac2 walk, header 8 and stride 32, finds none)
    uint32_t r0 = d->txsRecords;
    TxsRec data;
    data.seq = 100;
    feedTxs(d, TxsPkt().add(data).add(data));
    check(d->txsRecords == r0 + 2, "txs: two records of the AP in one packet are counted");
    check(d->txsLast[2] >> 16 == kApWcid && d->txsNss[1] == 2, "txs: the record is read at its own offset");

    // quiet twins: another station, a PPDU record (format 2, dropped as in mt7925_mac_add_txs), and a packet that holds only the header
    r0 = d->txsRecords;
    TxsRec other = data;
    other.wcid = 7;
    TxsRec badFmt = data;
    badFmt.fmt = 2;
    feedTxs(d, TxsPkt().add(other).add(badFmt));
    feedTxs(d, TxsPkt());
    check(d->txsRecords == r0, "txs: other WCID, format 2 and an empty packet change nothing");

    // packet sizes: 16 + 48 n bytes hold n records (64, 112 and 160 bytes); a partial record at the end is not read
    for (int n = 1; n <= 3; n++) {
        TxsPkt pk;
        for (int i = 0; i < n; i++) pk.add(data);
        r0 = d->txsRecords;
        feedTxs(d, pk);
        check(pk.b.size() == 16u + 48u * n && d->txsRecords == r0 + n, n == 1 ? "txs: a 64 byte packet holds one record" :
              n == 2 ? "txs: a 112 byte packet holds two records" : "txs: a 160 byte packet holds three records");
    }
    {
        TxsPkt pk;
        pk.add(data).add(data);
        for (size_t cut : { size_t(63), size_t(111), size_t(15), size_t(100) }) {
            r0 = d->txsRecords;
            d->txStatus(pk.b.data(), (uint32_t)cut);
            uint32_t want = cut >= 64 ? (uint32_t)((cut - 16) / 48) : 0;
            check(d->txsRecords == r0 + want, "txs: a packet cut inside a record only counts the whole records before it");
        }
    }

    // tx count: format 0 takes bits 29:25, format 1 takes 31:24
    uint32_t c0 = d->txsCountSum;
    TxsRec f0 = data, f1 = data;
    f0.count = 3;
    f1.fmt = 1;
    f1.count = 200;
    feedTxs(d, TxsPkt().add(f0));
    check(d->txsCountSum - c0 == 3, "txs: format 0 tx count from bits 29:25");
    c0 = d->txsCountSum;
    uint32_t cr0 = d->txsCountRecords, m0 = d->txsMpduSum;
    feedTxs(d, TxsPkt().add(f1));
    check(d->txsMpduSum - m0 == 200, "txs: format 1 MPDU count from bits 31:24");
    check(d->txsCountSum == c0 && d->txsCountRecords == cr0, "txs: an MPDU count is not added to the tries");

    // STBC halves the space-time streams: nss field 1 (two streams) with STBC is one stream
    uint32_t n0 = d->txsNss[0];
    TxsRec st = data;
    st.stbc = true;
    feedTxs(d, TxsPkt().add(st));
    check(d->txsNss[0] == n0 + 1, "txs: STBC halves the streams");

    // mt7925_mac_add_txs: a record whose PID is below 3 belongs to a frame that asked for no status
    r0 = d->txsRecords;
    TxsRec noStatus = data;
    for (uint32_t pid : { 0u, 1u, 2u }) {
        noStatus.pid = pid;
        feedTxs(d, TxsPkt().add(noStatus));
    }
    check(d->txsRecords == r0, "txs: PID 0, 1 and 2 are not counted");

    // rate and sequence number come from data frames only: a fixed-rate management record (PID 4) counts for the
    // supervisor but never replaces them
    TxsRec vht = data;
    vht.seq = 300;
    feedTxs(d, TxsPkt().add(vht));
    mtk_rate_info ri;
    memset(&ri, 0, sizeof(ri));
    d->rateInfo(&ri);
    check(ri.from_txs == 1 && ri.phy == MTK_PHY_VHT && ri.nss == 2 && ri.mcs == 9 && ri.bw_mhz == 80, "rate: VHT 80 MHz 2 streams MCS 9 from a data record");
    r0 = d->txsRecords;
    TxsRec mgmt;
    mgmt.pid = 4;
    mgmt.mode = 1;
    mgmt.nss = 0;
    mgmt.mcs = 4;                                // OFDM 12 Mb/s
    mgmt.bw = 0;
    mgmt.seq = 900;
    feedTxs(d, TxsPkt().add(mgmt));
    memset(&ri, 0, sizeof(ri));
    d->rateInfo(&ri);
    check(d->txsRecords == r0 + 1, "txs: a management record still counts for the supervisor");
    check(ri.from_txs == 1 && ri.phy == MTK_PHY_VHT && ri.bw_mhz == 80, "rate: a management record does not replace the data rate");
    d->txBaRequest();
    check(d->txBaSsn == 301, "ba: the ADDBA start sequence is the last data record's number plus one");
    checksCsa(d);                                   // last: it ends with the link going down
}

static void checksLeft(Core *d) {
    checksCountry(d);
    check(d->txBaTries == 0 && d->txBaRequests >= 4, "ba: the ADDBA attempts of the old link are not held against the next one");
    {   // the next link, as far as the gate sees it: everything else true, the first request may go out
        bool lu = d->linkUp, po = d->portOpen, ha = d->htActive, bo = d->txBaOn;
        auto tp = d->txPackets;
        d->linkUp = d->portOpen = d->htActive = d->txBaOn = true;
        d->txPackets = 201;
        check(d->baMayAsk(), "ba: a new link may ask for a block ack again");
        auto st = d->txBaState;
        d->txBaState = 1;
        d->txBaTries = 1;
        check(d->txBaRequests >= 4 && d->baMayAsk(), "ba: a link with tries left may ask, whatever earlier links asked");
        d->txBaTries = 4;
        check(!d->baMayAsk(), "ba: four tries on the new link end its attempts");
        d->txBaTries = 0;
        d->txBaState = st;
        d->linkUp = lu; d->portOpen = po; d->htActive = ha; d->txBaOn = bo; d->txPackets = tp;
    }
    check(!d->w6Pass, "w6: the pass of the old connection is gone with the link");
    d->tick();
    check(!d->w6Pass, "w6: the old counters do not pass a connection that has no traffic");
    // a new link starts without the old one's rate and sequence number
    mtk_rate_info ri;
    memset(&ri, 0, sizeof(ri));
    d->rateInfo(&ri);
    check(ri.from_txs == 0, "rate: no TX status rate after the link is gone");
    d->txBaRequest();
    check(d->txBaSsn == 0, "ba: no start sequence is carried over to the next link");
    // a late record of the old link, before the next one is up, is not that link's rate
    TxsRec late;
    feedTxs(d, TxsPkt().add(late));
    memset(&ri, 0, sizeof(ri));
    d->rateInfo(&ri);
    check(ri.from_txs == 0, "rate: a late data record while no link is up is not kept");

    // the W6 baselines are taken when the next link comes up, not when the last one went down: packets counted in
    // between belong to neither connection
    {
        bool lu = d->linkUp, po = d->portOpen;
        uint8_t js = d->joinState;
        d->rxPackets += 3;
        d->txPackets += 3;
        d->linkUp = true;
        d->joinUp();
        d->tick();
        check(!d->w6Pass, "w6: packets counted before the link came up do not pass it");
        d->rxPackets++;
        d->txPackets++;
        d->tick();
        check(d->w6Pass, "w6: traffic both ways after the link came up still passes it");   // quiet twin
        d->w6Pass = false;
        d->linkUp = lu; d->portOpen = po; d->joinState = js;
    }
}
