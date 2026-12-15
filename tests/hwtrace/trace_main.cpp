// <wtl> project: wtlwireless | file: tests/hwtrace/trace_main.cpp | author: watchthelight </wtl>
// Drives the real WTLWireless code against the fake MT7925 and writes the hardware trace.
// usage: hwtrace <trace.txt> [--cov <functions.txt>] [--props] [--pcidev hex] [--ops6] [--oldset]
//        [--chip 7925|7927] [--chipid hex] [--lnkctl hex] [--bootarg key=value]

#include "model.h"
#include <hw_shim.h>
#include <signal.h>
#if __has_include("WTLWireless.hpp")
#include "WTLWireless.hpp"
typedef WTLWireless Core;
#define CORE_SCOPE "WTLWireless::"
#else   // a tree from before the rename (compare.sh with an older ref)
#include "MtkWlan.hpp"
typedef MtkWlan Core;
#define CORE_SCOPE "MtkWlan::"
#endif

void hw_set_props(bool on);
const std::string &hw_trace_text();
void hw_model_set_scan_mode(int scanMode, int cancelMode);
bool hw_model_inject_scan_done(uint32_t exactLen, uint8_t token);

namespace {
// built on first use: instrumented static initialisers in the driver call the hook before main
std::set<void *> &covSet() { static std::set<void *> *s = new std::set<void *>; return *s; }
const char *g_tracePath = nullptr;

void writeTrace() {
    if (!g_tracePath) return;
    FILE *f = fopen(g_tracePath, "w");
    if (!f) return;
    const std::string &s = hw_trace_text();
    fwrite(s.data(), 1, s.size(), f);
    fclose(f);
}

void onCrash(int sig) {
    hw_trace("CRASH signal %d", sig);
    writeTrace();
    _exit(3);
}

void writeCoverage(const char *path) {
    std::set<std::string> names;
    for (void *fn : covSet()) {
        Dl_info di;
        if (!dladdr(fn, &di) || !di.dli_sname) continue;
        int st = 0;
        char *dm = abi::__cxa_demangle(di.dli_sname, nullptr, nullptr, &st);
        std::string n = st == 0 && dm ? dm : di.dli_sname;
        free(dm);
        size_t p = n.find('(');
        if (p != std::string::npos && n.compare(0, 11, "(anonymous ") != 0) n.resize(p);
        if (n.compare(0, sizeof(CORE_SCOPE) - 1, CORE_SCOPE) == 0 || n.compare(0, 4, "mtk_") == 0 || n.compare(0, 11, "(anonymous ") == 0 ||
            n.compare(0, 5, "Msg::") == 0)
            names.insert(n);
    }
    FILE *f = fopen(path, "w");
    if (!f) return;
    for (const std::string &n : names) fprintf(f, "%s\n", n.c_str());
    fclose(f);
}

// Tick the driver until done() or n ticks have passed; returns the ticks used
template <class F> int tickUntil(Core *d, int n, F done) {
    int i = 0;
    while (i < n && !done()) { d->tick(); i++; }
    return i;
}
}

extern "C" {
__attribute__((no_instrument_function)) void __cyg_profile_func_enter(void *fn, void *) { covSet().insert(fn); }
__attribute__((no_instrument_function)) void __cyg_profile_func_exit(void *, void *) {}
}

// --ops6: the v6 calls against the older ones, while joined. Extra lines, so never part of the compared trace.
static bool g_ops6 = false;
static bool g_scanEdges = false;
#ifdef MTK_CORE_API_V6
static void checkOps6(Core *d) {
    const mtk_core_ops_v6 *o = &Core::kOpsV6;
    if (o->v5.v4.v3.v2.v1.version != MTK_CORE_API_V6 || o->v5.v4.v3.v2.v1.size != sizeof(*o)) hw_trace("UNEXPECTED ops6 header");
    mtk_chip_info ci;
    memset(&ci, 0xee, sizeof(ci));
    ci.size = sizeof(ci);
    int rc = o->get_chip_info(d, &ci);
    hw_trace("OPS6 chip rc %d %s id %04x pci %04x bands %u/%u nss %u/%u bw %u/%u he %u/%u eht %u/%u fw '%s'", rc, ci.name, ci.chip_id,
             ci.pci_device, ci.bands, ci.hw_bands, ci.nss, ci.hw_nss, ci.max_bw, ci.hw_max_bw, ci.he, ci.hw_he, ci.eht, ci.hw_eht,
             ci.fw_version);
    if (rc || ci.size != sizeof(ci) || !ci.fw_version[0]) hw_trace("UNEXPECTED ops6 chip info");
    mtk_chip_info part;
    memset(&part, 0xee, sizeof(part));
    part.size = 8;                                         // an older caller: only size, chip_id and pci_device are written
    rc = o->get_chip_info(d, &part);
    if (rc || part.size != 8 || part.chip_id != ci.chip_id || (uint8_t)part.name[0] != 0xee) hw_trace("UNEXPECTED ops6 short chip info");

    uint8_t old[64];
    mtk_chan ch[64];
    uint32_t n1 = 0, n2 = 0, same = 0, dfs = 0, passive = 0, five = 0;
    o->v5.v4.v3.get_channels(d, old, 64, &n1);
    rc = o->get_channels2(d, ch, 64, &n2);
    for (uint32_t i = 0; i < n2 && i < n1; i++) {
        bool ok = ch[i].chan == old[i] && ch[i].center == old[i] && ch[i].bw == MTK_BW_20 &&
                  ch[i].band == (old[i] > 14 ? MTK_CHAN_5G : MTK_CHAN_2G) &&
                  !!(ch[i].flags & MTK_CHAN_F_DFS) == (old[i] >= 52 && old[i] <= 144);
        same += ok;
        dfs += !!(ch[i].flags & MTK_CHAN_F_DFS);
        passive += !!(ch[i].flags & MTK_CHAN_F_PASSIVE);
        five += ch[i].band == MTK_CHAN_5G;
    }
    hw_trace("OPS6 channels rc %d %u (old %u) agree %u 5g %u dfs %u passive %u", rc, n2, n1, same, five, dfs, passive);
    if (rc || !n2 || n1 != n2 || same != n2) hw_trace("UNEXPECTED ops6 channels");

    mtk_link_info li;
    mtk_chan lc;
    o->v5.v4.v3.v2.v1.get_link_info(d, &li);
    rc = o->get_link_chan(d, &lc);
    hw_trace("OPS6 link rc %d up %u band %u chan %u bw %u center %u flags %u", rc, li.up, lc.band, lc.chan, lc.bw, lc.center, lc.flags);
    if (li.up ? (rc || lc.chan != li.channel || lc.bw != li.bw || lc.center != li.center || lc.band != (li.channel > 14 ? 1 : 0)) : rc != -2)
        hw_trace("UNEXPECTED ops6 link chan");
}
#else
static void checkOps6(Core *) { hw_trace("UNEXPECTED ops6 asked of a core without it"); }
#endif

static void checkScanEdges(Core *d, const mtk_join_params &jp) {
#ifndef MTK_CORE_API_V2
    (void)d; (void)jp;
    hw_trace("UNEXPECTED scan-edges asked of a core without v2");
#else
    const mtk_core_ops_v2 *o2 = &Core::kOpsV2;

    struct ScanEdgeFe {
        uint32_t doneCalls = 0;
        int lastStatus = -99;
        uint32_t lastCount = 0;
    } feCtx;
    mtk_fe_callbacks_v2 cb = {};
    cb.v1.version = MTK_CORE_API_V2;
    cb.v1.size = sizeof(cb);
    cb.v1.ctx = &feCtx;
    cb.v1.rx_alloc = [](void *, uint32_t) -> mbuf_t { return nullptr; };
    cb.v1.rx = [](void *, mbuf_t) {};
    cb.v1.rx_flush = [](void *) {};
    cb.v1.link = [](void *, int, uint64_t) {};
    cb.v1.tx_space = [](void *) {};
    cb.scan_done = [](void *c, int st, uint32_t cnt) {
        auto *p = static_cast<ScanEdgeFe *>(c);
        p->doneCalls++;
        p->lastStatus = st;
        p->lastCount = cnt;
    };
    cb.join_result = [](void *, int, const uint8_t[6]) {};
    if (o2->v1.set_callbacks(d, &cb.v1) != 0) hw_trace("UNEXPECTED scan-edges set_callbacks");

    auto skipMs = [&](uint32_t ms) { d->ticks += ms; };

    // 1. V2 opScan contract while associated
    int v2rc = o2->scan(d);
    if (v2rc != 0 || !d->scanWanted || !d->userScanPending)
        hw_trace("UNEXPECTED v2 scan returned %d wanted=%d pending=%d", v2rc, d->scanWanted, d->userScanPending);
    d->scanWanted = false;
    d->userScanPending = false;
    hw_trace("SCAN_EDGES v2_scan_contract ok v2_rc=%d", v2rc);

    // Move to clean disconnected idle state so CM background join retries do not interfere with isolated scan tests
    d->coreDisconnect();
    tickUntil(d, 30, [&] { return d->joinState == 0 && !d->disconnectPending; });

    // 2. EARLY (EVENT_SCAN_DONE arrives during ScanStarting before UNI_SCAN_REQ ACK) -> buffered & consumed at ~502 ms
    d->scanEverDone = false;
    d->scanFinishedAt = 0;
    uint32_t early0 = d->scanEarlyConsumed, fails0 = d->scanFails, tPre = d->ticks;
    hw_model_set_scan_mode(1 /*EARLY 48B*/, 0);
    d->scanWanted = true;
    d->tick();
    uint32_t tStart = d->scanStartedAt;
    if (d->scanPhase != Core::ScanRunning || !d->scanDone || d->scanEarlyConsumed != early0 + 1)
        hw_trace("UNEXPECTED early not buffered/consumed phase=%u done=%d early=%u", (unsigned)d->scanPhase, d->scanDone, d->scanEarlyConsumed);
    tickUntil(d, 600, [&] { return d->scanEverDone; });
    uint32_t earlyElapsed = d->scanFinishedAt - tPre, earlySpan = d->scanFinishedAt - tStart;
    if (!d->scanEverDone || d->scanPhase != Core::ScanIdle || d->scanFails != fails0 || earlyElapsed != 502 || earlySpan != 501)
        hw_trace("UNEXPECTED early finish ever=%d phase=%u elapsed=%u span=%u", d->scanEverDone, (unsigned)d->scanPhase, earlyElapsed, earlySpan);
    hw_model_set_scan_mode(0, 0);
    hw_trace("SCAN_EDGES early_ok elapsed=%u span=%u early_consumed=%u", earlyElapsed, earlySpan, d->scanEarlyConsumed);

    // 3. EARLY + uniCmd failure -> buffered EVENT_SCAN_DONE must be discarded and state reverted to ScanIdle
    uint32_t finBeforeFail = d->scanFinishedAt, scansBeforeFail = d->scans, disc0 = d->scanEarlyDiscarded;
    fails0 = d->scanFails;
    d->scanEverDone = false;
    hw_model_set_scan_mode(2 /*EARLY 48B + drop command ACK*/, 0);
    int failRc = d->scanStart();
    if (failRc != -12 || d->scanEarlyDiscarded != disc0 + 1 || d->scanPhase != Core::ScanIdle || d->scanRunning ||
        d->scanDone || d->scanDoneBuffered || d->scanEverDone || d->scanFinishedAt != finBeforeFail ||
        d->scans != scansBeforeFail || d->scanFails != fails0 + 1)
        hw_trace("UNEXPECTED early_unicmd_fail rc=%d disc=%u phase=%u done=%d ever=%d",
                 failRc, d->scanEarlyDiscarded, (unsigned)d->scanPhase, d->scanDone, d->scanEverDone);
    d->uniCmdTimeouts = 0;
    d->fwDead = false;
    hw_model_set_scan_mode(0, 0);
    hw_trace("SCAN_EDGES early_unicmd_fail ok rc=%d discarded=%u", failRc, d->scanEarlyDiscarded);

    // 4. Protocol-grounded mode gating & packet lengths
    {
        if (d->scanMode != Core::ScanModeSequenced || !(d->fwCaps & Core::MTK_FW_CAP_SCAN_SEQ))
            hw_trace("UNEXPECTED default scanMode=%u caps=0x%x", (unsigned)d->scanMode, d->fwCaps);

        uint32_t short0 = d->evShort, stale0 = d->scanStaleSeq, bad0 = d->scanBadLen, drop0 = d->scanUnverifiedDrop;
        d->scanPhase = Core::ScanStarting;
        d->activeScanToken = 0x85;
        d->scanDone = d->scanDoneBuffered = false;
        uint8_t p43[43] = {}; p43[36] = 0x0e;
        d->noteEvent(p43, 43);
        uint8_t p44[44] = {}; p44[36] = 0x0e;
        d->noteEvent(p44, 44);
        for (uint32_t bl = 45; bl <= 47; bl++) {
            uint8_t pBad[47] = {}; pBad[36] = 0x0e; pBad[44] = 0x85;
            d->noteEvent(pBad, bl);
        }
        uint8_t p48Zero[48] = {}; p48Zero[36] = 0x0e; p48Zero[44] = 0x00;
        d->noteEvent(p48Zero, 48);
        uint8_t p48Wrong[48] = {}; p48Wrong[36] = 0x0e; p48Wrong[44] = 0x84;
        d->noteEvent(p48Wrong, 48);
        if (d->evShort != short0 + 1 || d->scanUnverifiedDrop != drop0 + 1 || d->scanBadLen != bad0 + 3 ||
            d->scanStaleSeq != stale0 + 2 || d->scanDoneBuffered || d->scanDone ||
            d->scanMode != Core::ScanModeSequenced)
            hw_trace("UNEXPECTED ScanStarting filter short=%u drop=%u bad=%u stale=%u buf=%d mode=%u",
                     d->evShort, d->scanUnverifiedDrop, d->scanBadLen, d->scanStaleSeq, d->scanDoneBuffered, (unsigned)d->scanMode);
        d->scanPhase = Core::ScanIdle;

        hw_model_set_scan_mode(3 /*NO_DONE*/, 0);
        if (d->scanStart() != 0) hw_trace("UNEXPECTED pkt_formats scanStart");
        uint8_t wantTok = d->activeScanToken;
        stale0 = d->scanStaleSeq;
        bad0 = d->scanBadLen;
        drop0 = d->scanUnverifiedDrop;
        hw_model_inject_scan_done(44, 0x00);
        hw_model_inject_scan_done(45, wantTok);
        hw_model_inject_scan_done(46, wantTok);
        hw_model_inject_scan_done(47, wantTok);
        d->tick();
        if (d->scanDone || d->scanPhase != Core::ScanRunning || d->scanUnverifiedDrop != drop0 + 1 ||
            d->scanBadLen != bad0 + 3 || d->scanMode != Core::ScanModeSequenced)
            hw_trace("UNEXPECTED Sequenced short/badlen accepted done=%d drop=%u bad=%u",
                     d->scanDone, d->scanUnverifiedDrop, d->scanBadLen);
        hw_model_inject_scan_done(48, 0x00);
        d->tick();
        if (d->scanDone || d->scanPhase != Core::ScanRunning || d->scanStaleSeq != stale0 + 1)
            hw_trace("UNEXPECTED 48B p44=0 accepted done=%d stale=%u", d->scanDone, d->scanStaleSeq);
        hw_model_inject_scan_done(48, (uint8_t)(wantTok ^ 1u));
        d->tick();
        if (d->scanDone || d->scanPhase != Core::ScanRunning || d->scanStaleSeq != stale0 + 2)
            hw_trace("UNEXPECTED 48B wrong seq accepted done=%d stale=%u", d->scanDone, d->scanStaleSeq);
        d->scanEverDone = false;
        uint32_t f0 = d->scanFinishedAt;
        hw_model_inject_scan_done(48, wantTok);
        tickUntil(d, 520, [&] { return d->scanEverDone; });
        if (!d->scanEverDone || d->scanPhase != Core::ScanIdle || d->scanFinishedAt <= f0)
            hw_trace("UNEXPECTED 48B right seq failed ever=%d", d->scanEverDone);

        d->setFwScanCaps(0);
        if (d->scanMode != Core::ScanModeUnsequenced) hw_trace("UNEXPECTED unseq mode switch");
        hw_model_set_scan_mode(3 /*NO_DONE*/, 0);
        if (d->scanStart() != 0) hw_trace("UNEXPECTED unseq pkt_formats scanStart");
        bad0 = d->scanBadLen;
        hw_model_inject_scan_done(45, 0);
        hw_model_inject_scan_done(46, 0);
        hw_model_inject_scan_done(47, 0);
        hw_model_inject_scan_done(48, d->activeScanToken);
        d->tick();
        if (d->scanDone || d->scanBadLen != bad0 + 4)
            hw_trace("UNEXPECTED unseq badlen/48B accepted done=%d bad=%u", d->scanDone, d->scanBadLen);
        d->scanEverDone = false;
        f0 = d->scanFinishedAt;
        hw_model_inject_scan_done(44, 0);
        tickUntil(d, 520, [&] { return d->scanEverDone; });
        if (!d->scanEverDone || d->scanFinishedAt <= f0)
            hw_trace("UNEXPECTED unseq len=44 failed");

        d->scanEverDone = false;
        f0 = d->scanFinishedAt;
        hw_model_set_scan_mode(4 /*PURE_44B*/, 0);
        d->scanWanted = true;
        tickUntil(d, 550, [&] { return d->scanEverDone; });
        if (!d->scanEverDone || d->scanFinishedAt <= f0)
            hw_trace("UNEXPECTED actual len=44 failed");
        d->scanEverDone = false;
        f0 = d->scanFinishedAt;
        hw_model_set_scan_mode(5 /*EARLY_44B*/, 0);
        d->scanWanted = true;
        tickUntil(d, 550, [&] { return d->scanEverDone; });
        if (!d->scanEverDone || d->scanFinishedAt <= f0)
            hw_trace("UNEXPECTED actual early len=44 failed");

        d->setFwScanCaps(Core::MTK_FW_CAP_SCAN_SEQ);
        hw_model_set_scan_mode(0, 0);
        hw_trace("SCAN_EDGES pkt_formats ok short=1 badlen45_47_rej=1 seq_44_rej=1 p48_zero_rej=1 p48_wrong_rej=1 p48_right_ok=1 unseq_44_ok=1");
    }

    // 5. IDLE & ScanCancelling ignore + zero timestamp refresh
    {
        d->scanEverDone = false;
        uint32_t f0 = d->scanFinishedAt, ign0 = d->scanIgnoredIdle, bad0 = d->scanBadLen, drop0 = d->scanUnverifiedDrop;
        hw_model_inject_scan_done(44, 0);
        hw_model_inject_scan_done(46, 0);
        hw_model_inject_scan_done(48, d->activeScanToken);
        d->tick();
        if (d->scanIgnoredIdle != ign0 + 2 || d->scanUnverifiedDrop != drop0 + 1 || d->scanBadLen != bad0 + 1 ||
            d->scanDone || d->scanDoneBuffered || d->scanEverDone || d->scanFinishedAt != f0)
            hw_trace("UNEXPECTED idle event polluted state ign=%u drop=%u bad=%u ever=%d",
                     d->scanIgnoredIdle, d->scanUnverifiedDrop, d->scanBadLen, d->scanEverDone);

        hw_model_set_scan_mode(3 /*NO_DONE*/, 3 /*CANCEL_DRAIN_48B*/);
        if (d->scanStart() != 0) hw_trace("UNEXPECTED cancelling test scanStart");
        ign0 = d->scanIgnoredIdle;
        skipMs(20001u);
        d->scanService();
        if (d->scanPhase != Core::ScanIdle || d->scanIgnoredIdle != ign0 + 1 || d->scanEverDone ||
            d->scanFinishedAt != f0 || d->prevScanUnresolved || d->unseqDebt != 0)
            hw_trace("UNEXPECTED ScanCancelling drain phase=%u ign=%u unres=%d debt=%u",
                     (unsigned)d->scanPhase, d->scanIgnoredIdle, d->prevScanUnresolved, d->unseqDebt);

        d->setFwScanCaps(0);
        hw_model_set_scan_mode(3 /*NO_DONE*/, 5 /*CANCEL_BAD_46B*/);
        if (d->scanStart() != 0) hw_trace("UNEXPECTED cancel bad46 scanStart");
        bad0 = d->scanBadLen;
        skipMs(20001u);
        d->scanService();
        if (d->scanPhase != Core::ScanIdle || d->scanBadLen != bad0 + 1 || !d->prevScanUnresolved || d->unseqDebt != 1)
            hw_trace("UNEXPECTED cancel bad46 confirmed boundary bad=%u unres=%d debt=%u",
                     d->scanBadLen, d->prevScanUnresolved, d->unseqDebt);
        d->scanAbort(true);
        d->setFwScanCaps(Core::MTK_FW_CAP_SCAN_SEQ);
        hw_model_set_scan_mode(0, 0);
        hw_trace("SCAN_EDGES idle_and_cancelling ok idle_ign=%u bad_len=%u", d->scanIgnoredIdle, d->scanBadLen);
    }

    // 6. 127 -> 1 wraparound, cross-band (0x01 vs 0x81), and full-127-wrap modulo-127 wire token check
    {
        hw_model_set_scan_mode(3 /*NO_DONE*/, 0);
        d->scanSeq = 0x7e;
        if (d->scanStart() != 0 || d->scanSeq != 0x7f || d->activeScanToken != 0xff)
            hw_trace("UNEXPECTED wrap pre-7f tok=0x%02x", d->activeScanToken);
        skipMs(20001u);
        d->scanService();
        if (!d->prevScanUnresolved || d->scanStart() != 0 || d->scanSeq != 0x01 || d->activeScanToken != 0x81)
            hw_trace("UNEXPECTED wrap 7f->01 tok=0x%02x", d->activeScanToken);
        uint32_t stale0 = d->scanStaleSeq;
        hw_model_inject_scan_done(48, 0xff);
        d->tick();
        if (d->scanDone || d->scanStaleSeq != stale0 + 1)
            hw_trace("UNEXPECTED wrap stale 0xff accepted");
        d->scanEverDone = false;
        hw_model_inject_scan_done(48, 0x81);
        tickUntil(d, 520, [&] { return d->scanEverDone; });
        if (!d->scanEverDone || d->prevScanUnresolved)
            hw_trace("UNEXPECTED wrap 0x81 not accepted");

        const MtkChip *origChip = d->chip;
        d->chip = mtkChipForPci(0x7927);
        d->devBand = 1;
        d->scanSeq = 0;
        if (d->scanStart() != 0 || d->activeScanToken != 0x81) hw_trace("UNEXPECTED crossband band1 start");
        stale0 = d->scanStaleSeq;
        hw_model_inject_scan_done(48, 0x01);
        d->tick();
        if (d->scanDone || d->scanStaleSeq != stale0 + 1) hw_trace("UNEXPECTED crossband 0x01 accepted on band 1");
        d->scanEverDone = false;
        hw_model_inject_scan_done(48, 0x81);
        tickUntil(d, 520, [&] { return d->scanEverDone; });
        if (!d->scanEverDone) hw_trace("UNEXPECTED crossband 0x81 failed");

        d->devBand = 0;
        d->scanSeq = 0;
        if (d->scanStart() != 0 || d->activeScanToken != 0x01) hw_trace("UNEXPECTED crossband band0 start");
        stale0 = d->scanStaleSeq;
        hw_model_inject_scan_done(48, 0x81);
        d->tick();
        if (d->scanDone || d->scanStaleSeq != stale0 + 1) hw_trace("UNEXPECTED crossband 0x81 accepted on band 0");
        d->scanEverDone = false;
        hw_model_inject_scan_done(48, 0x01);
        tickUntil(d, 520, [&] { return d->scanEverDone; });
        if (!d->scanEverDone) hw_trace("UNEXPECTED crossband 0x01 failed");
        d->chip = origChip;
        d->devBand = 0;

        d->scanSeq = 0;
        if (d->scanStart() != 0) hw_trace("UNEXPECTED wrap127 round 1");
        uint8_t round1Tok = d->activeScanToken;
        d->scanAbort(true);
        for (int k = 0; k < 126; k++) d->scanSeq = (uint8_t)((d->scanSeq % 0x7f) + 1);
        if (d->scanSeq != 0x7f || d->scanStart() != 0) hw_trace("UNEXPECTED wrap127 round 128");
        uint8_t round128Tok = d->activeScanToken;
        if (round128Tok != round1Tok) hw_trace("UNEXPECTED wrap127 token 0x%02x != 0x%02x", round128Tok, round1Tok);
        d->scanEverDone = false;
        hw_model_inject_scan_done(48, round1Tok);
        tickUntil(d, 520, [&] { return d->scanEverDone; });
        if (!d->scanEverDone) hw_trace("UNEXPECTED wrap127 completion");
        hw_model_set_scan_mode(0, 0);
        hw_trace("SCAN_EDGES wrap_crossband_alias ok wrap_7f_01=1 crossband=1 wrap127_alias_tok=0x%02x", round128Tok);
    }

    // All unsequenced tests run explicitly in ScanModeUnsequenced
    d->setFwScanCaps(0);

    // 7. Unsequenced stale-44 after cancel-ok (no drain): quiet wait NEVER clears unresolved
    {
        skipMs(15000u);
        uint32_t fBefore = d->scanFinishedAt;
        d->scanEverDone = false;
        hw_model_set_scan_mode(3 /*NO_DONE*/, 0 /*CANCEL_OK_NO_DRAIN*/);
        if (o2->scan(d) != 0) hw_trace("UNEXPECTED 7a scan");
        d->tick();
        skipMs(20001u);
        d->tick();
        if (d->scanCancelLastRc != 0 || d->scanFinishedAt != fBefore || !d->prevScanUnresolved ||
            feCtx.lastStatus != -1 || o2->scan(d) != 0)
            hw_trace("UNEXPECTED 7a timeout state fin=%u/%u unres=%d rc=%d st=%d",
                     d->scanFinishedAt, fBefore, d->prevScanUnresolved, d->scanCancelLastRc, feCtx.lastStatus);
        tickUntil(d, 500, [] { return false; });
        if (d->scanPhase != Core::ScanIdle || !d->prevScanUnresolved || d->scanFinishedAt != fBefore)
            hw_trace("UNEXPECTED 7a started before 1s pacing");
        tickUntil(d, 1300, [&] { return d->scanPhase == Core::ScanRunning; });
        int running = (d->scanPhase == Core::ScanRunning);
        int unresolved = d->prevScanUnresolved ? 1 : 0;
        if (!running || !unresolved || d->scanFinishedAt != fBefore)
            hw_trace("UNEXPECTED 7a round2 pre-inject running=%d unresolved=%d fin=%u/%u",
                     running, unresolved, d->scanFinishedAt, fBefore);
        hw_model_inject_scan_done(44, 0);
        tickUntil(d, 750, [&] { return d->scanFinishedAt > fBefore; });
        int advanced = (d->scanFinishedAt > fBefore) ? 1 : 0;
        int status = feCtx.lastStatus;
        if (advanced != 0 || status != -2 || !d->prevScanUnresolved || d->scanEverDone)
            hw_trace("UNEXPECTED 7a stale-44 accepted adv=%d st=%d unres=%d ever=%d",
                     advanced, status, d->prevScanUnresolved, d->scanEverDone);
        d->scanAbort(true);
        hw_trace("SCAN_EDGES audit_stale44_cancel_ok ok running=%d unresolved=%d advanced=%d status=%d",
                 running, unresolved, advanced, status);
    }

    // 8. Unsequenced stale-44 after cancel-fail (-12): 5 s pacing NEVER clears unresolved
    {
        skipMs(15000u);
        uint32_t fBefore = d->scanFinishedAt;
        d->scanEverDone = false;
        hw_model_set_scan_mode(3 /*NO_DONE*/, 1 /*CANCEL_DROP_ACK*/);
        if (o2->scan(d) != 0) hw_trace("UNEXPECTED 8a scan");
        d->tick();
        skipMs(20001u);
        d->tick();
        if (d->scanCancelLastRc != -12 || d->fwDead || d->scanFinishedAt != fBefore || !d->prevScanUnresolved ||
            o2->scan(d) != 0)
            hw_trace("UNEXPECTED 8a cancel_fail state rc=%d dead=%d fin=%u/%u unres=%d",
                     d->scanCancelLastRc, d->fwDead, d->scanFinishedAt, fBefore, d->prevScanUnresolved);
        skipMs(2000u);
        d->tick();
        if (d->scanPhase != Core::ScanIdle || !d->prevScanUnresolved || d->scanFinishedAt != fBefore)
            hw_trace("UNEXPECTED 8a bypassed 5s cancel_fail pacing");
        skipMs(3100u);
        tickUntil(d, 700, [&] { return d->scanPhase == Core::ScanRunning; });
        int running = (d->scanPhase == Core::ScanRunning);
        int unresolved = d->prevScanUnresolved ? 1 : 0;
        if (!running || !unresolved || d->scanFinishedAt != fBefore)
            hw_trace("UNEXPECTED 8a round2 pre-inject running=%d unresolved=%d fin=%u/%u",
                     running, unresolved, d->scanFinishedAt, fBefore);
        hw_model_inject_scan_done(44, 0);
        tickUntil(d, 750, [&] { return d->scanFinishedAt > fBefore; });
        int advanced = (d->scanFinishedAt > fBefore) ? 1 : 0;
        int status = feCtx.lastStatus;
        if (advanced != 0 || status != -2 || !d->prevScanUnresolved || d->fwDead || d->scanEverDone)
            hw_trace("UNEXPECTED 8a stale-44-cancel-fail accepted adv=%d st=%d unres=%d dead=%d",
                     advanced, status, d->prevScanUnresolved, d->fwDead);
        hw_model_set_scan_mode(0, 0);
        d->scanAbort(true);
        d->uniCmdTimeouts = 0;
        d->fwDead = false;
        hw_trace("SCAN_EDGES audit_stale44_cancel_fail ok running=%d unresolved=%d advanced=%d status=%d",
                 running, unresolved, advanced, status);
    }

    // 9. Duplicate late 44B packets & consecutive timeouts + bounded reload recovery
    {
        skipMs(15000u);
        uint32_t fBefore = d->scanFinishedAt;
        hw_model_set_scan_mode(3 /*NO_DONE*/, 0 /*CANCEL_OK_NO_DRAIN*/);
        if (d->scanStart() != 0) hw_trace("UNEXPECTED 9 scanStart");
        skipMs(20001u);
        d->scanService();

        uint32_t ign0 = d->scanIgnoredIdle;
        hw_model_inject_scan_done(44, 0);
        hw_model_inject_scan_done(44, 0);
        d->tick();
        if (d->scanIgnoredIdle != ign0 + 2 || !d->prevScanUnresolved || d->scanFinishedAt != fBefore)
            hw_trace("UNEXPECTED 9a idle dup 44B cleared unres=%d ign=%u", d->prevScanUnresolved, d->scanIgnoredIdle);

        d->scanWanted = false;
        if (d->scanStart() != 0) hw_trace("UNEXPECTED 9b scanStart");
        hw_model_inject_scan_done(44, 0);
        hw_model_inject_scan_done(44, 0);
        tickUntil(d, 600, [&] { return d->scanPhase == Core::ScanIdle; });
        if (d->scanFinishedAt != fBefore || feCtx.lastStatus != -2 || !d->prevScanUnresolved)
            hw_trace("UNEXPECTED 9b dup 44B in round2 polluted fin=%u/%u st=%d unres=%d",
                     d->scanFinishedAt, fBefore, feCtx.lastStatus, d->prevScanUnresolved);

        d->scanWanted = false;
        hw_model_set_scan_mode(5 /*EARLY_44B*/, 0);
        if (d->scanStart() != 0) hw_trace("UNEXPECTED 9c early unconf scanStart");
        if (d->scanDone || d->scanDoneBuffered || !d->unseqAmbiguousSeen)
            hw_trace("UNEXPECTED 9c early while unresolved buffered done=%d buf=%d amb=%d",
                     d->scanDone, d->scanDoneBuffered, d->unseqAmbiguousSeen);
        tickUntil(d, 50, [&] { return d->scanPhase == Core::ScanIdle; });
        if (d->scanFinishedAt != fBefore || feCtx.lastStatus != -2 || !d->prevScanUnresolved)
            hw_trace("UNEXPECTED 9c early unconf succeeded fin=%u/%u st=%d", d->scanFinishedAt, fBefore, feCtx.lastStatus);
        d->scanAbort(true);

        uint32_t reloads9d = d->scanResyncReloads;
        hw_model_set_scan_mode(3 /*NO_DONE*/, 0);
        if (d->scanStart() != 0) hw_trace("UNEXPECTED 9d r1");
        skipMs(20001u);
        d->scanService();
        hw_model_set_scan_mode(3 /*NO_DONE*/, 2 /*CANCEL_DRAIN_1x44B*/);
        if (d->scanStart() != 0) hw_trace("UNEXPECTED 9d r2");
        skipMs(20001u);
        d->scanService();
        if (!d->prevScanUnresolved || d->unseqDebt != 2 || d->scanFinishedAt != fBefore)
            hw_trace("UNEXPECTED 9d consec timeout 1x44B drain altered state unres=%d debt=%u", d->prevScanUnresolved, d->unseqDebt);
        hw_model_set_scan_mode(3 /*NO_DONE*/, 4 /*CANCEL_DRAIN_2x44B*/);
        if (d->scanStart() != 0) hw_trace("UNEXPECTED 9d r3");
        skipMs(20001u);
        d->scanService();
        if (!d->prevScanUnresolved || d->unseqDebt != 3 || d->scanFinishedAt != fBefore)
            hw_trace("UNEXPECTED 9d consec timeout 2x44B drain altered state unres=%d debt=%u", d->prevScanUnresolved, d->unseqDebt);
        hw_model_set_scan_mode(3 /*NO_DONE*/, 2 /*CANCEL_DRAIN_1x44B*/);
        if (d->scanStart() != 0) hw_trace("UNEXPECTED 9d r4");
        hw_model_inject_scan_done(44, 0);
        d->tick();
        if (d->scanFinishedAt != fBefore || feCtx.lastStatus != -2 ||
            d->scanResyncReloads != reloads9d + 1 || d->prevScanUnresolved || d->unseqDebt != 0)
            hw_trace("UNEXPECTED 9d r4 bounded reload state fin=%u/%u st=%d reloads=%u unres=%d debt=%u",
                     d->scanFinishedAt, fBefore, feCtx.lastStatus, d->scanResyncReloads, d->prevScanUnresolved, d->unseqDebt);
        hw_model_set_scan_mode(4 /*PURE_44B*/, 0);
        tickUntil(d, 800, [&] { return d->scanFinishedAt > fBefore; });
        if (d->scanFinishedAt <= fBefore || feCtx.lastStatus != 0)
            hw_trace("UNEXPECTED 9d post-reload round failed fin=%u/%u st=%d", d->scanFinishedAt, fBefore, feCtx.lastStatus);
        hw_trace("SCAN_EDGES unseq_dup_late_consec ok idle_dup_rej=1 round_dup_rej=1 early_unconf_rej=1 consec_drain_rej=1");
    }

    // 10. Cancel-drain 44B (and 2x44B) NEVER clears unresolved; delayed dup 44B rejected
    {
        skipMs(15000u);
        uint32_t fBefore = d->scanFinishedAt;
        uint32_t ign0 = d->scanIgnoredIdle;
        d->scanEverDone = false;
        hw_model_set_scan_mode(3 /*NO_DONE*/, 2 /*CANCEL_DRAIN_44B*/);
        if (o2->scan(d) != 0) hw_trace("UNEXPECTED 10 scan");
        d->tick();
        skipMs(20001u);
        d->tick();
        if (d->scanCancelLastRc != 0 || !d->prevScanUnresolved || d->unseqDebt != 1 ||
            d->scanIgnoredIdle != ign0 + 1 || d->scanFinishedAt != fBefore || feCtx.lastStatus != -1)
            hw_trace("UNEXPECTED 10 cancel-drain cleared boundary rc=%d unres=%d debt=%u ign=%u fin=%u/%u",
                     d->scanCancelLastRc, d->prevScanUnresolved, d->unseqDebt, d->scanIgnoredIdle, d->scanFinishedAt, fBefore);
        hw_model_set_scan_mode(3 /*NO_DONE*/, 0);
        if (o2->scan(d) != 0) hw_trace("UNEXPECTED 10 r2 scan");
        tickUntil(d, 500, [] { return false; });
        if (d->scanPhase != Core::ScanIdle || !d->prevScanUnresolved || d->unseqDebt != 1)
            hw_trace("UNEXPECTED 10 bypassed 1s pacing phase=%u unres=%d", (unsigned)d->scanPhase, d->prevScanUnresolved);
        tickUntil(d, 1300, [&] { return d->scanPhase == Core::ScanRunning; });
        int running = (d->scanPhase == Core::ScanRunning) ? 1 : 0;
        int unresolved = d->prevScanUnresolved ? 1 : 0;
        uint8_t debtBefore = d->unseqDebt;
        if (!running || !unresolved || debtBefore != 1 || d->scanFinishedAt != fBefore)
            hw_trace("UNEXPECTED 10 pre-inject running=%d unresolved=%d debt=%u fin=%u/%u",
                     running, unresolved, debtBefore, d->scanFinishedAt, fBefore);
        hw_model_inject_scan_done(44, 0);
        tickUntil(d, 750, [&] { return d->scanFinishedAt > fBefore; });
        int advanced = (d->scanFinishedAt > fBefore) ? 1 : 0;
        int status = feCtx.lastStatus;
        if (advanced != 0 || status != -2 || !d->prevScanUnresolved || d->unseqDebt != 1 || d->scanEverDone)
            hw_trace("UNEXPECTED 10 cancel-drain dup 44B accepted adv=%d st=%d unres=%d debt=%u ever=%d",
                     advanced, status, d->prevScanUnresolved, d->unseqDebt, d->scanEverDone);

        d->scanAbort(true);
        d->scanEverDone = false;
        hw_model_set_scan_mode(3 /*NO_DONE*/, 4 /*CANCEL_DRAIN_2x44B*/);
        if (o2->scan(d) != 0) hw_trace("UNEXPECTED 10b scan");
        d->tick();
        skipMs(20001u);
        d->tick();
        if (d->scanCancelLastRc != 0 || !d->prevScanUnresolved || d->unseqDebt != 1)
            hw_trace("UNEXPECTED 10b 2x44B cancel drain cleared unres=%d debt=%u", d->prevScanUnresolved, d->unseqDebt);
        hw_model_set_scan_mode(3 /*NO_DONE*/, 0);
        if (o2->scan(d) != 0) hw_trace("UNEXPECTED 10b r2 scan");
        tickUntil(d, 1300, [&] { return d->scanPhase == Core::ScanRunning; });
        if (d->scanPhase != Core::ScanRunning || !d->prevScanUnresolved)
            hw_trace("UNEXPECTED 10b round2 not running/unresolved");
        hw_model_inject_scan_done(44, 0);
        tickUntil(d, 750, [&] { return d->scanFinishedAt > fBefore; });
        if (d->scanFinishedAt != fBefore || feCtx.lastStatus != -2 || !d->prevScanUnresolved)
            hw_trace("UNEXPECTED 10b 2x44B dup accepted fin=%u/%u st=%d unres=%d",
                     d->scanFinishedAt, fBefore, feCtx.lastStatus, d->prevScanUnresolved);
        d->scanAbort(true);
        hw_trace("SCAN_EDGES audit_cancel_drain_dup_44b ok running=%d unresolved=%d debt=%u advanced=%d status=%d",
                 running, unresolved, debtBefore, advanced, status);
    }

    // 11. Bounded disconnected channel re-init (reload() -> hwStart() + hwInit()) across cancel modes & wait cap
    {
        for (int cmode : { 0 /*CANCEL_OK_NO_DRAIN*/, 1 /*CANCEL_DROP_ACK*/, 2 /*CANCEL_DRAIN_44B*/ }) {
            skipMs(15000u);
            uint32_t fBefore = d->scanFinishedAt;
            uint32_t reloads0 = d->scanResyncReloads;
            uint32_t paceMs = cmode == 1 ? 5050u : 1050u;
            hw_model_set_scan_mode(3 /*NO_DONE*/, cmode);
            if (o2->scan(d) != 0) hw_trace("UNEXPECTED 11(%d) initial scan", cmode);
            d->tick();
            skipMs(20001u);
            d->tick();
            if (!d->prevScanUnresolved || d->scanFinishedAt != fBefore)
                hw_trace("UNEXPECTED 11(%d) timeout setup", cmode);

            for (int r = 1; r <= (int)Core::kMaxUnseqRecoveryRetries; r++) {
                if (o2->scan(d) != 0) hw_trace("UNEXPECTED 11(%d) r%d scan", cmode, r);
                skipMs(paceMs);
                tickUntil(d, 50, [&] { return d->scanPhase == Core::ScanRunning; });
                if (d->scanPhase != Core::ScanRunning || !d->prevScanUnresolved)
                    hw_trace("UNEXPECTED 11(%d) r%d not running/unresolved", cmode, r);
                hw_model_inject_scan_done(44, 0);
                d->tick();
                if (feCtx.lastStatus != -2 || d->scanFinishedAt != fBefore)
                    hw_trace("UNEXPECTED 11(%d) r%d status=%d fin=%u/%u", cmode, r, feCtx.lastStatus, d->scanFinishedAt, fBefore);
            }
            hw_model_set_scan_mode(4 /*PURE_44B*/, 0);
            if (d->scanResyncReloads != reloads0 + 1 || d->prevScanUnresolved || d->unseqDebt != 0 ||
                d->scanMode != Core::ScanModeUnsequenced || !d->scanWanted)
                hw_trace("UNEXPECTED 11(%d) bounded reload failed reloads=%u unres=%d mode=%u wanted=%d",
                         cmode, d->scanResyncReloads, d->prevScanUnresolved, (unsigned)d->scanMode, d->scanWanted);
            tickUntil(d, 800, [&] { return d->scanFinishedAt > fBefore; });
            if (d->scanFinishedAt <= fBefore || !d->scanEverDone || feCtx.lastStatus != 0)
                hw_trace("UNEXPECTED 11(%d) post-resync 44B round failed fin=%u/%u st=%d",
                         cmode, d->scanFinishedAt, fBefore, feCtx.lastStatus);
        }
        {
            skipMs(15000u);
            uint32_t fBefore = d->scanFinishedAt;
            uint32_t reloads0 = d->scanResyncReloads;
            hw_model_set_scan_mode(3 /*NO_DONE*/, 0);
            if (o2->scan(d) != 0) hw_trace("UNEXPECTED 11w initial scan");
            d->tick();
            skipMs(20001u);
            d->tick();
            if (o2->scan(d) != 0) hw_trace("UNEXPECTED 11w retry scan");
            skipMs(Core::kMaxUnseqRecoveryWaitMs + 100u);
            tickUntil(d, 50, [&] { return d->scanPhase == Core::ScanRunning; });
            if (d->scanPhase != Core::ScanRunning || !d->prevScanUnresolved || d->unseqRecoveryRetries != 1)
                hw_trace("UNEXPECTED 11w pre-inject running=%d unres=%d retries=%u",
                         d->scanPhase == Core::ScanRunning, d->prevScanUnresolved, d->unseqRecoveryRetries);
            hw_model_inject_scan_done(44, 0);
            d->tick();
            hw_model_set_scan_mode(4 /*PURE_44B*/, 0);
            if (feCtx.lastStatus != -2 || d->scanFinishedAt != fBefore ||
                d->scanResyncReloads != reloads0 + 1 || d->prevScanUnresolved)
                hw_trace("UNEXPECTED 11w wait-cap reload failed st=%d fin=%u/%u reloads=%u unres=%d",
                         feCtx.lastStatus, d->scanFinishedAt, fBefore, d->scanResyncReloads, d->prevScanUnresolved);
            tickUntil(d, 800, [&] { return d->scanFinishedAt > fBefore; });
            if (d->scanFinishedAt <= fBefore || feCtx.lastStatus != 0)
                hw_trace("UNEXPECTED 11w post-wait-cap 44B round failed");
        }
        hw_trace("SCAN_EDGES recover_44b_bounded_resync ok reloads=%u", d->scanResyncReloads);
    }

    // 12. Non-reset abort (scanAbort(false)) preserves prevScanUnresolved & unseqDebt; late 44B still rejected
    {
        skipMs(15000u);
        uint32_t fBefore = d->scanFinishedAt;
        d->scanEverDone = false;
        hw_model_set_scan_mode(3 /*NO_DONE*/, 1 /*CANCEL_DROP_ACK*/);
        d->scanStart();
        skipMs(20001u);
        d->scanService();
        hw_model_set_scan_mode(3 /*NO_DONE*/, 0);
        d->scanStart();
        uint32_t cbBeforeAbort = feCtx.doneCalls;
        d->scanAbort(false);
        if (d->scanPhase != Core::ScanIdle || !d->prevScanUnresolved || d->unseqDebt != 2 ||
            d->scanFinishedAt != fBefore || feCtx.doneCalls != cbBeforeAbort + 1 || feCtx.lastStatus != -1)
            hw_trace("UNEXPECTED 12 non-reset abort cleared unresolved phase=%u unres=%d debt=%u",
                     (unsigned)d->scanPhase, d->prevScanUnresolved, d->unseqDebt);
        if (o2->scan(d) != 0) hw_trace("UNEXPECTED 12 scan");
        tickUntil(d, 1300, [&] { return d->scanPhase == Core::ScanRunning; });
        int running = (d->scanPhase == Core::ScanRunning) ? 1 : 0;
        int unresolved = d->prevScanUnresolved ? 1 : 0;
        uint8_t debtBefore = d->unseqDebt;
        hw_model_inject_scan_done(44, 0);
        tickUntil(d, 750, [&] { return d->scanFinishedAt > fBefore; });
        int advanced = (d->scanFinishedAt > fBefore) ? 1 : 0;
        int status = feCtx.lastStatus;
        if (!running || !unresolved || debtBefore != 2 || advanced != 0 || status != -2 || !d->prevScanUnresolved || d->scanEverDone)
            hw_trace("UNEXPECTED 12 non-reset abort late 44B accepted adv=%d st=%d unres=%d debt=%u",
                     advanced, status, d->prevScanUnresolved, d->unseqDebt);
        d->scanAbort(true);
        d->uniCmdTimeouts = 0;
        d->fwDead = false;
        hw_trace("SCAN_EDGES audit_nonreset_abort_late_44b ok running=%d unresolved=%d debt=%u advanced=%d status=%d",
                 running, unresolved, debtBefore, advanced, status);
    }

    // 13. Explicit firmware reload (reload() -> hwStart() + hwInit() -> scanAbort(true)) clears unresolved
    {
        skipMs(15000u);
        uint32_t fBefore = d->scanFinishedAt;
        hw_model_set_scan_mode(3 /*NO_DONE*/, 1 /*CANCEL_DROP_ACK*/);
        d->scanStart();
        skipMs(20001u);
        d->scanService();
        if (!d->prevScanUnresolved || d->scanFinishedAt != fBefore) hw_trace("UNEXPECTED 13 timeout setup");
        hw_model_set_scan_mode(4 /*PURE_44B*/, 0);
        int rrc = d->reload("scan-edges-44b");
        if (rrc != 0 || d->scanPhase != Core::ScanIdle || d->prevScanUnresolved || d->unseqDebt != 0 ||
            !d->scanWanted || d->scanFinishedAt != fBefore || d->scanMode != Core::ScanModeUnsequenced)
            hw_trace("UNEXPECTED 13 reload reset rc=%d unres=%d fin=%u/%u mode=%u",
                     rrc, d->prevScanUnresolved, d->scanFinishedAt, fBefore, (unsigned)d->scanMode);
        tickUntil(d, 800, [&] { return d->scanFinishedAt > fBefore; });
        d->rejoinPending = false;
        if (d->scanFinishedAt <= fBefore || !d->scanEverDone || d->prevScanUnresolved || feCtx.lastStatus != 0)
            hw_trace("UNEXPECTED 13 post-reload 44B round failed");
        hw_trace("SCAN_EDGES recover_44b_fw_reload ok");
    }

    // 14. Active link preservation during Unsequenced recovery retries & retry cap
    {
        hw_model_set_scan_mode(4 /*PURE_44B*/, 0);
        if (d->coreJoin(&jp) != 0) hw_trace("UNEXPECTED 14 join req");
        tickUntil(d, 3000, [&] { return d->joinState == 5 || (d->joinState == 0 && d->joinFailures); });
        if (d->joinState != 5 || !d->linkUp || !d->portOpen)
            hw_trace("UNEXPECTED 14 join setup state=%u up=%d port=%d", d->joinState, d->linkUp, d->portOpen);

        skipMs(15000u);
        uint32_t savedStallMs = d->super.stall_ms;
        d->super.stall_ms = 0;
        uint32_t fBefore = d->scanFinishedAt;
        uint32_t joins0 = d->joins, deauths0 = d->deauths, reloads0 = d->scanResyncReloads, def0 = d->scanResyncDeferred;
        hw_model_set_scan_mode(3 /*NO_DONE*/, 0 /*CANCEL_OK_NO_DRAIN*/);
        if (o2->scan(d) != 0) hw_trace("UNEXPECTED 14 timeout scan");
        d->tick();
        skipMs(20001u);
        d->tick();
        for (int r = 1; r <= (int)Core::kMaxUnseqRecoveryRetries; r++) {
            if (o2->scan(d) != 0) hw_trace("UNEXPECTED 14 r%d scan", r);
            skipMs(1050u);
            tickUntil(d, 50, [&] { return d->scanPhase == Core::ScanRunning; });
            hw_model_inject_scan_done(44, 0);
            d->tick();
            if (d->joinState != 5 || !d->linkUp || !d->portOpen || d->joins != joins0 || d->deauths != deauths0 ||
                d->scanResyncReloads != reloads0 || d->scanFinishedAt != fBefore || feCtx.lastStatus != -2)
                hw_trace("UNEXPECTED 14 r%d disrupted link or polluted state=%u up=%d reloads=%u st=%d",
                         r, d->joinState, d->linkUp, d->scanResyncReloads, feCtx.lastStatus);
        }
        if (d->scanResyncDeferred != def0 + 1 || !d->prevScanUnresolved)
            hw_trace("UNEXPECTED 14 connected cap did not defer def=%u unres=%d", d->scanResyncDeferred, d->prevScanUnresolved);

        skipMs(Core::kUnseqCooldownTicks + 100u);
        hw_model_set_scan_mode(3 /*NO_DONE*/, 2 /*CANCEL_DRAIN_44B*/);
        if (o2->scan(d) != 0) hw_trace("UNEXPECTED 14 post-cooldown scan");
        tickUntil(d, 50, [&] { return d->scanPhase == Core::ScanRunning; });
        hw_model_inject_scan_done(44, 0);
        d->tick();
        if (!d->prevScanUnresolved || d->joinState != 5 || !d->linkUp || !d->portOpen ||
            d->joins != joins0 || d->scanResyncReloads != reloads0 ||
            d->scanFinishedAt != fBefore || feCtx.lastStatus != -2)
            hw_trace("UNEXPECTED 14 post-cooldown connected state unres=%d state=%u reloads=%u fin=%u/%u st=%d",
                     d->prevScanUnresolved, d->joinState, d->scanResyncReloads, d->scanFinishedAt, fBefore, feCtx.lastStatus);

        d->coreDisconnect();
        tickUntil(d, 30, [&] { return d->joinState == 0 && !d->disconnectPending; });
        for (int r = 2; r <= (int)Core::kMaxUnseqRecoveryRetries; r++) {
            if (o2->scan(d) != 0) hw_trace("UNEXPECTED 14 disc r%d scan", r);
            skipMs(1050u);
            tickUntil(d, 50, [&] { return d->scanPhase == Core::ScanRunning; });
            hw_model_inject_scan_done(44, 0);
            d->tick();
            if (feCtx.lastStatus != -2 || d->scanFinishedAt != fBefore)
                hw_trace("UNEXPECTED 14 disc r%d st=%d fin=%u/%u", r, feCtx.lastStatus, d->scanFinishedAt, fBefore);
        }
        hw_model_set_scan_mode(4 /*PURE_44B*/, 0);
        if (d->scanResyncReloads != reloads0 + 1 || d->prevScanUnresolved || d->unseqDebt != 0 || !d->scanWanted)
            hw_trace("UNEXPECTED 14 post-disc reload failed reloads=%u unres=%d debt=%u wanted=%d",
                     d->scanResyncReloads, d->prevScanUnresolved, d->unseqDebt, d->scanWanted);
        tickUntil(d, 800, [&] { return d->scanFinishedAt > fBefore; });
        if (d->scanFinishedAt <= fBefore || feCtx.lastStatus != 0)
            hw_trace("UNEXPECTED 14 post-disc fresh 44B round failed fin=%u/%u st=%d",
                     d->scanFinishedAt, fBefore, feCtx.lastStatus);
        d->super.stall_ms = savedStallMs;
        hw_trace("SCAN_EDGES active_link_preserved ok link_up=1 joins=%u reloads=%u deferred=%u",
                 d->joins, d->scanResyncReloads, d->scanResyncDeferred);
    }

    // Restore Sequenced Mode and confirm associated state before exiting scan-edges
    d->setFwScanCaps(Core::MTK_FW_CAP_SCAN_SEQ);
    hw_model_set_scan_mode(0, 0);
    if (d->joinState != 5) {
        if (d->coreJoin(&jp) != 0) hw_trace("UNEXPECTED scan-edges rejoin req");
        tickUntil(d, 3000, [&] { return d->joinState == 5 || (d->joinState == 0 && d->joinFailures); });
        if (d->joinState != 5) hw_trace("UNEXPECTED scan-edges final rejoin state=%u", d->joinState);
    }
    d->feFallbackDone = true;
    o2->v1.set_callbacks(d, nullptr);
    hw_trace("SCAN_EDGES ok early_ok %u early_drop %u idle_ign %u stale_seq %u bad_len %u unseq_drop %u unconf %u resync %u/%u reloads %u deferred %u recoveries %u",
             d->scanEarlyConsumed, d->scanEarlyDiscarded, d->scanIgnoredIdle, d->scanStaleSeq, d->scanBadLen,
             d->scanUnverifiedDrop, d->scanUnconfirmedDone, d->scanResyncSuccesses, d->scanResyncAttempts,
             d->scanResyncReloads, d->scanResyncDeferred, d->scanRecoveries);
#endif
}

int main(int argc, char **argv) {
    const char *covPath = nullptr;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--cov") && i + 1 < argc) covPath = argv[++i];
        else if (!strcmp(argv[i], "--props")) hw_set_props(true);
        else if (!strcmp(argv[i], "--ops6")) g_ops6 = true;
        else if (!strcmp(argv[i], "--scan-edges")) g_scanEdges = true;
        else if (!strcmp(argv[i], "--oldset")) g_hw_old_set = true;
        else if (!strcmp(argv[i], "--chip") && i + 1 < argc) g_hw_chip = (uint16_t)strtoul(argv[++i], nullptr, 16);
        else if (!strcmp(argv[i], "--chipid") && i + 1 < argc) g_hw_chipid_raw = (int)strtoul(argv[++i], nullptr, 16);
        else if (!strcmp(argv[i], "--lnkctl") && i + 1 < argc) g_hw_lnkctl = (int)strtoul(argv[++i], nullptr, 16);
        else if (!strcmp(argv[i], "--bootarg") && i + 1 < argc) hw_set_bootarg(argv[++i]);
        else if (!strcmp(argv[i], "--pcidev") && i + 1 < argc) g_hw_pci_device = (uint16_t)strtoul(argv[++i], nullptr, 16);
        else g_tracePath = argv[i];
    }
    if (!g_tracePath) { fprintf(stderr, "usage: hwtrace <trace.txt> [--cov file] [--props] [--pcidev hex]\n"); return 2; }
    for (int s : { SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE, SIGTRAP }) signal(s, onCrash);

    g_model = new Mt7925Model;
    IOPCIDevice *pci = new IOPCIDevice;
    Core *d = new Core;
    d->init();

    // 1. PCI start: BAR0, ownership handshake, CHIPID gate, then hwStart (WFSYS reset, rings, prefetch, IRQ mask,
    //    patch and RAM download) and hwInit (NIC capability, MDP, DEV_INFO, domain, CLC, SKU, RTS, RX filter)
    hw_trace("PHASE start");
    d->start(pci);
    bool up = d->timer != nullptr && !d->fwDead;

    if (up) {
        // 2. the tick starts the first firmware scan; the fake air answers with three beacons and SCAN_DONE
        hw_trace("PHASE scan");
        tickUntil(d, 3000, [&] { return d->scanEverDone; });

        // 3. join the open 5 GHz AP through the connection manager (as the user client would ask): BSS_INFO, STA_REC,
        //    ROC, auth, assoc, then BSS_INFO and STA_REC for the link
        hw_trace("PHASE join");
        mtk_join_params jp = {};
        jp.version = MTK_USER_API_VERSION;
        jp.key_type = MTK_KEY_NONE;
        jp.ssid_len = (uint8_t)strlen("WTL-OPEN-5G");
        memcpy(jp.ssid, "WTL-OPEN-5G", jp.ssid_len);
        if (d->coreJoin(&jp) != 0) hw_trace("UNEXPECTED coreJoin");
        tickUntil(d, 3000, [&] { return d->joinState == 5 || (d->joinState == 0 && d->joinFailures); });
        tickUntil(d, 50, [] { return false; });
        if (g_ops6) checkOps6(d);
        if (g_scanEdges) checkScanEdges(d, jp);

        // 4. leave: deauth, STA_REC remove, BSS_INFO off
        hw_trace("PHASE disconnect");
        d->coreDisconnect();
        tickUntil(d, 20, [] { return false; });

        // 5. a new country: channel domain, CLC and per-rate power again
        hw_trace("PHASE country");
        Core::opSetCountry(d, "DE");
        tickUntil(d, 400, [&] { return !d->countryPending; });

        // 6. register windows: first and last word of every fixed window, the L1 and L2 remap paths, a direct offset
        hw_trace("PHASE regmap");
        static const struct { uint32_t phys, maps, size; } kProbe[] = {
#include "regmap_probe.inc"
        };
        for (const auto &w : kProbe) {
            d->rr(w.phys);
            if (w.maps + w.size <= 0x200000) d->rr(w.phys + w.size - 4);
        }
        for (uint32_t a : { 0x18000000u, 0x18011100u, 0x70010200u, 0x7c3ffffcu, 0x60000000u, 0x83000010u, 0x00001000u })
            d->rr(a);
        d->wr(0x18011100u, 0x2);
        d->wr(0x60000004u, 0x1);

        // 7. supervisor reload: chip reset and firmware download a second time over the existing rings
        hw_trace("PHASE reload");
        int rc = d->reload("hwtrace");
        hw_trace("RELOAD rc %d", rc);
    }

    // 8. restart: quiesce (driver own, DMA off, WFSYS reset), then stop
    hw_trace("PHASE shutdown");
    d->systemWillShutdown(kIOMessageSystemWillRestart);
    hw_trace("PHASE stop");
    d->stop(pci);

    hw_trace("RESULT up %d join_state %u joins %u scans %u links %u", up, d->joinState, d->joins, d->scans, d->joinedOnce);
    writeTrace();
    if (covPath) writeCoverage(covPath);
    return 0;
}
