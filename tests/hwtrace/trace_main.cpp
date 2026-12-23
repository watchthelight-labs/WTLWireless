// <wtl> project: wtlwireless | file: tests/hwtrace/trace_main.cpp | author: watchthelight </wtl>
// Drives the real WTLWireless code against the fake MT7925 and writes the hardware trace.
// usage: hwtrace <trace.txt> [--cov <functions.txt>] [--props] [--pcidev hex] [--ops6] [--oldset]
//        [--chip 7925|7927] [--chipid hex] [--lnkctl hex] [--semget n] [--log] [--bootarg key=value] [--checks]
//        [--maxticks n] [--longline]
//        hwtrace <trace.txt> --fault <kind> <n> | --gone <n>   |   hwtrace <trace.txt> --sweep <accepted.txt> [--list] [--stride n]   (fault.cpp)

#include "model.h"
#include "fault.h"
#include "core_class.h"
#include <hw_shim.h>
#include <signal.h>
#include <sys/file.h>

void hw_set_props(bool on);
const std::string &hw_trace_text();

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
    hw_trace("CRASH signal %d in %s", sig, hw_crash_where().c_str());
    writeTrace();
    _exit(3);
}

void writeCoverage(const char *path, const char *mode = "w") {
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
    FILE *f = fopen(path, mode);
    if (!f) return;
    flock(fileno(f), LOCK_EX);   // the children of the sweep append at the same time
    for (const std::string &n : names) fprintf(f, "%s\n", n.c_str());
    fclose(f);
}

// --maxticks n: no wait below may last longer than n ticks (run.sh uses it to see that a wait that does not finish is reported)
int g_maxTicks = 0;

// Tick the driver until done() or n ticks have passed; returns the ticks used
template <class F> int tickUntil(Core *d, int n, F done) {
    if (g_maxTicks && n > g_maxTicks) n = g_maxTicks;
    int i = 0;
    while (i < n && !done()) { d->tick(); i++; }
    return i;
}
}

// the sweep: its children append what they ran (the file is sorted and made unique by whoever reads it)
void hw_cov_append(const char *path) { writeCoverage(path, "a"); }

extern "C" {
__attribute__((no_instrument_function)) void __cyg_profile_func_enter(void *fn, void *) { covSet().insert(fn); }
__attribute__((no_instrument_function)) void __cyg_profile_func_exit(void *, void *) {}
}

// --ops6: the v6 calls against the older ones, while joined. Extra lines, so never part of the compared trace.
static bool g_ops6 = false;
static bool g_longLine = false;   // --longline: one trace line of 700 characters, to see that lines are not cut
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

#include "checks.inc"

bool g_stopBusy = false;                // --stopbusy: the front end fallback thread call still runs when stop() is called
const char *g_hw_phase = "";
bool g_hw_started = false;
static void phase(const char *p) { g_hw_phase = p; hw_trace("PHASE %s", p); }

// The whole scenario, from the PCI start to stop(); the same code runs for the trace, with a fault point selected, and in the sweep.
bool hw_scenario(IOPCIDevice *pci, Core *d) {
    // 1. PCI start: BAR0, ownership handshake, CHIPID gate, then hwStart (WFSYS reset, rings, prefetch, IRQ mask,
    //    patch and RAM download) and hwInit (NIC capability, MDP, DEV_INFO, domain, CLC, SKU, RTS, RX filter)
    if (g_checks) check(!opsOffered(d), "ops: a core that has not been started gives out no table");   // the default of coreReady
    phase("start");
    bool started = g_hw_started = d->start(pci);   // IOKit calls stop() only for a service whose start() said yes
    bool up = started && d->timer != nullptr && !d->fwDead;
    if (g_checks && !started && opsOffered(d)) hw_trace("UNEXPECTED ops table offered by a core whose start failed");

    if (up) {
        // 2. the tick starts the first firmware scan; the fake air answers with three beacons and SCAN_DONE
        phase("scan");
        int used = tickUntil(d, 3000, [&] { return d->scanEverDone; });
        if (!d->scanEverDone) hw_trace("UNEXPECTED scan did not finish in %d ticks", used);

        // 3. join the open 5 GHz AP through the connection manager (as the user client would ask): BSS_INFO, STA_REC,
        //    ROC, auth, assoc, then BSS_INFO and STA_REC for the link
        phase("join");
        mtk_join_params jp = {};
        jp.version = MTK_USER_API_VERSION;
        jp.key_type = MTK_KEY_NONE;
        jp.ssid_len = (uint8_t)strlen("WTL-OPEN-5G");
        memcpy(jp.ssid, "WTL-OPEN-5G", jp.ssid_len);
        if (d->coreJoin(&jp) != 0) hw_trace("UNEXPECTED coreJoin");
        used = tickUntil(d, 3000, [&] { return d->joinState == 5 || (d->joinState == 0 && d->joinFailures); });
        if (!(d->joinState == 5 || (d->joinState == 0 && d->joinFailures))) hw_trace("UNEXPECTED join did not finish in %d ticks", used);
        tickUntil(d, 50, [] { return false; });
        if (g_ops6) checkOps6(d);
        if (g_checks) checksLinked(d);

        // 4. leave: deauth, STA_REC remove, BSS_INFO off
        phase("disconnect");
        d->coreDisconnect();
        tickUntil(d, 20, [] { return false; });
        if (g_checks) checksLeft(d);

        // 5. a new country: channel domain, CLC and per-rate power again
        phase("country");
        Core::opSetCountry(d, "DE");
        used = tickUntil(d, 400, [&] { return !d->countryPending; });
        if (d->countryPending) hw_trace("UNEXPECTED country change did not finish in %d ticks", used);

        // 6. register windows: first and last word of every fixed window, the L1 and L2 remap paths, a direct offset
        phase("regmap");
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
        phase("reload");
        int rc = d->reload("hwtrace");
        hw_trace("RELOAD rc %d", rc);
    }

    // 8. restart: quiesce (driver own, DMA off, WFSYS reset), then stop
    if (started) {
        phase("shutdown");
        d->systemWillShutdown(kIOMessageSystemWillRestart);
        phase("stop");
        if (g_stopBusy) d->feFallbackBusy = true;
        d->stop(pci);
    }

    if (g_checks) hw_trace("CHECKS ok %d fail %d", g_checkOk, g_checkBad);
    hw_trace("RESULT up %d join_state %u joins %u scans %u links %u", up, d->joinState, d->joins, d->scans, d->joinedOnce);
    return up;
}

int main(int argc, char **argv) {
    const char *covPath = nullptr, *sweepFile = nullptr;
    bool sweepList = false;
    int sweepStride = 1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--cov") && i + 1 < argc) covPath = argv[++i];
        else if (!strcmp(argv[i], "--props")) hw_set_props(true);
        else if (!strcmp(argv[i], "--ops6")) g_ops6 = true;
        else if (!strcmp(argv[i], "--checks")) g_checks = true;
        else if (!strcmp(argv[i], "--stopbusy")) g_stopBusy = true;
        else if (!strcmp(argv[i], "--oldset")) g_hw_old_set = true;
        else if (!strcmp(argv[i], "--log")) g_hw_log = true;
        else if (!strcmp(argv[i], "--semget") && i + 1 < argc) g_hw_semget = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--maxticks") && i + 1 < argc) g_maxTicks = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--longline")) g_longLine = true;
        else if (!strcmp(argv[i], "--chip") && i + 1 < argc) g_hw_chip = (uint16_t)strtoul(argv[++i], nullptr, 16);
        else if (!strcmp(argv[i], "--chipid") && i + 1 < argc) g_hw_chipid_raw = (int)strtoul(argv[++i], nullptr, 16);
        else if (!strcmp(argv[i], "--lnkctl") && i + 1 < argc) g_hw_lnkctl = (int)strtoul(argv[++i], nullptr, 16);
        else if (!strcmp(argv[i], "--bootarg") && i + 1 < argc) hw_set_bootarg(argv[++i]);
        else if (!strcmp(argv[i], "--pcidev") && i + 1 < argc) g_hw_pci_device = (uint16_t)strtoul(argv[++i], nullptr, 16);
        else if (!strcmp(argv[i], "--fault") && i + 2 < argc) { g_hwf.kind = hw_fault_kind(argv[i + 1]); g_hwf.target = atoi(argv[i + 2]); i += 2; }
        else if (!strcmp(argv[i], "--gone") && i + 1 < argc) g_hwf.goneAfter = atol(argv[++i]);
        else if (!strcmp(argv[i], "--sweep") && i + 1 < argc) sweepFile = argv[++i];
        else if (!strcmp(argv[i], "--list")) sweepList = true;
        else if (!strcmp(argv[i], "--stride") && i + 1 < argc) sweepStride = atoi(argv[++i]);
        else g_tracePath = argv[i];
    }
    if (sweepFile) return fault_sweep(sweepFile, sweepList, sweepStride, covPath);
    if (!g_tracePath || g_hwf.kind == -2) { fprintf(stderr, "usage: hwtrace <trace.txt> [--cov file] [--props] [--pcidev hex] [--ops6] [--oldset] [--maxticks n] [--longline]\n"
            "       [--chip 7925|7927] [--chipid hex] [--lnkctl hex] [--semget n] [--log] [--bootarg key=value] [--checks] [--stopbusy]\n"
            "       [--fault alloc|wait|drop|err n] [--gone n]   (one fault point or a card that is gone after n accesses)\n"
            "       hwtrace --sweep <accepted.txt> [--list] [--stride n] [--cov file]   (every fault point once, every gone point; see README.md)\n"); return 2; }
    for (int s : { SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE, SIGTRAP }) signal(s, onCrash);

    if (g_longLine) hw_trace("LONGLINE %0700d", 0);
    fault_begin();
    g_model = new Mt7925Model;
    IOPCIDevice *pci = new IOPCIDevice;
    Core *d = new Core;
    d->init();
    if (g_hwf.kind != -1 || g_hwf.goneAfter >= 0) g_hwf.record = true;

    bool up = hw_scenario(pci, d);
    if (g_hwf.kind != -1 || g_hwf.goneAfter >= 0) fault_trace_report(pci, d, up);
    writeTrace();
    if (covPath) writeCoverage(covPath);
    return 0;
}
