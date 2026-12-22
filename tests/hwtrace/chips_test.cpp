// <wtl> project: wtlwireless | file: tests/hwtrace/chips_test.cpp | author: watchthelight </wtl>
// Invariants over every row of the chip table (kChips in src/core/MtkChip.cpp), in the style of the Linux xe KUnit tests
// that check every platform description: the table is data, so a wrong row is found by asking questions of the rows
// and not by running a card. A new row gets all of these checks without a line of test code.
//
//   chips_test <MtkRegs.cpp> <driver source>...
//
// MtkChip.cpp is included here (its table sits in an anonymous namespace). The window lookup of WTLWireless::regAddr is
// repeated below, and the comparison "ofs > size" or "ofs >= size" is read from MtkRegs.cpp so that a change there is
// followed. The driver sources are scanned for hex literals that fall on a window edge (see edgeAddressesUsed).
//
// Findings that are known and understood are listed in kKnown with a reason. A finding that is not listed fails the run,
// and a listed one that no longer shows up fails it too, so the list cannot go stale.

#include "MtkChip.cpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

constexpr uint32_t kBar = 0x200000;       // the BAR0 size regAddr() assumes: offsets below it are used as they are

struct Known { const char *tag; const char *reason; };
// tag = the finding's text up to the first colon, with the chip name in it
const Known kKnown[] = {
    { "MT7925 map window 0x7c500000 reaches past the BAR", "the row is 0x200000 long at BAR offset 0x60000, so it ends at 0x260000 and overlaps the windows below it. Linux v6.18 has 0x2000000 here and Linux master changed it. Nothing in the driver addresses 0x7c500000 and up (the scan below), so it is left as it is" },
    { "MT7925 map window 0x7c500000 overlaps 23 other windows in the BAR", "same row, same reason" },
};
std::vector<std::string> g_findings;
std::set<std::string> g_seenKnown;
int g_checks = 0, edgeAliases = 0, shadowedStarts = 0;

void finding(const std::string &text) { g_findings.push_back(text); }
void check() { g_checks++; }

std::string hex(uint32_t v) {
    char b[16];
    snprintf(b, sizeof b, "0x%08x", v);
    return b;
}

bool lookupEdgeIsGreater = true;           // true: "ofs > size" (a window also takes the address just past its end)

// the lookup of WTLWireless::regAddr: first window that takes the address, BAR offset or -1 when none does
long lookup(const MtkChip &c, uint32_t addr, bool strict) {
    for (uint16_t i = 0; i < c.nFixedMap; i++) {
        const MtkRegMap &m = c.fixedMap[i];
        if (addr < m.phys) continue;
        uint32_t ofs = addr - m.phys;
        if (strict ? ofs >= m.size : (lookupEdgeIsGreater ? ofs > m.size : ofs >= m.size)) continue;
        return (long)(m.maps + ofs);
    }
    return -1;
}

std::string readFile(const char *path) {
    std::ifstream f(path, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

// every hex literal of a source file, comments included (a literal in a comment is not code, so they are cut first)
std::set<uint32_t> hexLiterals(const std::string &src) {
    std::string code;
    for (size_t i = 0; i < src.size(); i++) {
        if (src.compare(i, 2, "//") == 0) { while (i < src.size() && src[i] != '\n') i++; code += '\n'; continue; }
        if (src.compare(i, 2, "/*") == 0) { size_t e = src.find("*/", i + 2); i = e == std::string::npos ? src.size() : e + 1; code += ' '; continue; }
        code += src[i];
    }
    std::set<uint32_t> out;
    for (size_t i = 0; i + 2 < code.size(); i++) {
        if (code[i] != '0' || (code[i + 1] != 'x' && code[i + 1] != 'X')) continue;
        if (i > 0 && (isalnum((unsigned char)code[i - 1]) || code[i - 1] == '_')) continue;
        size_t j = i + 2;
        unsigned long long v = 0;
        int n = 0;
        while (j < code.size() && isxdigit((unsigned char)code[j])) { v = v * 16 + (isdigit((unsigned char)code[j]) ? code[j] - '0' : (tolower(code[j]) - 'a' + 10)); j++; n++; }
        if (n && v <= 0xffffffffull) out.insert((uint32_t)v);
        i = j;
    }
    return out;
}

void checkChip(const MtkChip &c, const std::set<uint32_t> &used) {
    const std::string N = c.name ? c.name : "?";

    // identity
    check(); if (!c.name || !*c.name) finding("chip " + hex(c.id) + ": the name is empty");
    check(); if (c.id == 0) finding(N + ": the chip id is zero");
    check(); if (!c.pciIds || !c.pciIds[0]) finding(N + ": the PCI ID list is empty");
    if (c.pciIds) {
        std::set<uint16_t> seen;
        for (const uint16_t *p = c.pciIds; *p; p++) {
            check(); if (!seen.insert(*p).second) finding(N + ": PCI ID " + hex(*p) + " is listed twice");
        }
        check(); if (!seen.count(c.id)) finding(N + ": the chip id " + hex(c.id) + " is not among its PCI IDs");
    }

    // firmware
    for (int k = 0; k < 2; k++) {
        const MtkFwBlob &b = k ? c.ram : c.patch;
        const std::string w = N + (k ? " ram" : " patch");
        check(); if (!b.data || !b.len || !*b.len) finding(w + " firmware: no data or zero length"); else if (*b.len < 1024) finding(w + " firmware: only " + std::to_string(*b.len) + " bytes");
        check(); if (!b.name || !*b.name) finding(w + " firmware: no name");
        check();
        if (!b.sha256 || strlen(b.sha256) != 64) finding(w + " firmware: the SHA-256 is not 64 characters");
        else for (const char *p = b.sha256; *p; p++) if (!isxdigit((unsigned char)*p)) { finding(w + " firmware: the SHA-256 has a character that is not hex"); break; }
    }
    check(); if (c.patch.data == c.ram.data) finding(N + ": patch and ram are the same blob");

    // fixed map (rows that share one table are checked once)
    static std::set<const MtkRegMap *> doneMaps;
    std::map<uint32_t, int> overlaps;
    bool mapDone = c.fixedMap && !doneMaps.insert(c.fixedMap).second;
    check(); if (!c.fixedMap || c.nFixedMap == 0) { finding(N + ": the fixed map is empty"); return; }
    for (uint16_t i = 0; i < c.nFixedMap && !mapDone; i++) {
        const MtkRegMap &a = c.fixedMap[i];
        const std::string wa = N + " map window " + hex(a.phys);
        check(); if (a.size == 0) finding(wa + " has size 0");
        check(); if (a.phys < kBar) finding(wa + " starts below 0x200000, where regAddr() never looks it up");
        check(); if ((uint64_t)a.maps + a.size > kBar) finding(wa + " reaches past the BAR");
        check(); if ((uint64_t)a.phys + a.size > 0xffffffffull) finding(wa + " runs past 32 bits");
        for (uint16_t j = i + 1; j < c.nFixedMap; j++) {
            const MtkRegMap &b = c.fixedMap[j];
            check(); if (a.phys == b.phys) finding(wa + " is listed twice");
            check(); if (a.phys < (uint64_t)b.phys + b.size && b.phys < (uint64_t)a.phys + a.size && a.phys != b.phys) finding(wa + " overlaps window " + hex(b.phys) + " on the bus");
            check(); if (a.maps < (uint64_t)b.maps + b.size && b.maps < (uint64_t)a.maps + a.size) overlaps[a.size > b.size ? a.phys : b.phys]++;
        }
    }
    for (const auto &o : overlaps) finding(N + " map window " + hex(o.first) + " overlaps " + std::to_string(o.second) + " other windows in the BAR");
    // the lookup: the first and the last byte of each window must come out where the row says, and the address just past
    // the end must not come out inside this window (with "ofs > size" it does)
    for (uint16_t i = 0; i < c.nFixedMap && !mapDone; i++) {
        const MtkRegMap &m = c.fixedMap[i];
        const std::string wa = N + " map window " + hex(m.phys);
        long first = lookup(c, m.phys, false), last = lookup(c, m.phys + m.size - 1, false);
        // a window whose own first address goes elsewhere is a table or lookup defect; it hurts only when the driver uses an address there
        check(); if (first != (long)m.maps && (uint64_t)m.maps + m.size <= kBar) {
            if (used.count(m.phys)) finding(wa + ": its first address is taken by an earlier window, and the driver uses this address");
            else shadowedStarts++;
        }
        check(); if (last != (long)(m.maps + m.size - 1) && (uint64_t)m.maps + m.size <= kBar) finding(wa + ": its last address is taken by an earlier window");
        if ((uint64_t)m.maps + m.size > kBar) {
            auto it = used.lower_bound(m.phys);
            check(); if (it != used.end() && *it < m.phys + m.size) finding(wa + " reaches past the BAR, and the driver uses " + hex(*it) + " in it");
        }
        uint32_t edge = m.phys + m.size;
        long got = lookup(c, edge, false), want = lookup(c, edge, true);
        check();
        if (got != want) {
            // an edge address that nothing uses does no harm; one that the driver uses is read from or written to the wrong register
            if (used.count(edge)) finding(N + " map window " + hex(m.phys) + " edge " + hex(edge) + ": regAddr gives " + (got < 0 ? "none" : hex((uint32_t)got)) + ", the table says " +
                                           (want < 0 ? "no window" : hex((uint32_t)want)) + ", and the driver uses this address");
            else edgeAliases++;
        }
    }

    // RX rings and their interrupt bits
    std::vector<std::pair<uint8_t, uint32_t>> rx = { { c.rxqMcu, c.irqRxMcu }, { c.rxqData, c.irqRxData } };
    if (c.rxqWa) rx.push_back({ c.rxqWa, c.irqRxWa });
    for (size_t i = 0; i < rx.size(); i++) {
        check(); if (rx[i].first > 15) finding(N + ": RX ring " + std::to_string(rx[i].first) + " is not a WFDMA0 ring (0 to 15)");
        check(); if (__builtin_popcount(rx[i].second) != 1) finding(N + ": RX ring " + std::to_string(rx[i].first) + " interrupt mask " + hex(rx[i].second) + " is not one bit");
        for (size_t j = i + 1; j < rx.size(); j++) {
            check(); if (rx[i].first == rx[j].first) finding(N + ": two RX roles share ring " + std::to_string(rx[i].first));
            check(); if (rx[i].second == rx[j].second) finding(N + ": two RX roles share the interrupt mask " + hex(rx[i].second));
        }
    }
    {
        // the ring number and the bit differ by the same amount for every ring of a chip
        int off0 = __builtin_ctz(rx[0].second) - rx[0].first;
        for (size_t i = 1; i < rx.size(); i++) {
            check(); if (rx[i].second && __builtin_ctz(rx[i].second) - rx[i].first != off0) finding(N + ": RX ring " + std::to_string(rx[i].first) + " has its interrupt bit at a different distance from the ring number than ring " + std::to_string(rx[0].first));
        }
    }
    check(); if (c.rxqWa == 0 && c.irqRxWa) finding(N + ": an extra-ring interrupt mask without an extra ring");
    check(); if (c.rxqWa && !c.irqRxWa) finding(N + ": an extra ring without an interrupt mask");

    // prefetch: ring entries (offsets 0x600 to 0x6ff) must lay their buffers end to end, one entry is depth * 16 long
    check(); if (!c.prefetch || !c.nPrefetch) finding(N + ": the prefetch table is empty");
    std::set<uint16_t> seenOfs;
    long expectBase = -1;
    for (uint8_t i = 0; i < c.nPrefetch; i++) {
        const MtkPrefetch &p = c.prefetch[i];
        check(); if (!seenOfs.insert(p.ofs).second) finding(N + ": prefetch offset " + hex(p.ofs) + " is written twice");
        check(); if (p.ofs & 3) finding(N + ": prefetch offset " + hex(p.ofs) + " is not 4-byte aligned");
        if (p.ofs < 0x600 || p.ofs > 0x6ff || p.readBack) continue;
        uint32_t base = p.val >> 16, depth = p.val & 0xffff;
        check(); if (depth == 0) finding(N + ": prefetch offset " + hex(p.ofs) + " has depth 0");
        check(); if (expectBase >= 0 && (long)base != expectBase) finding(N + ": prefetch offset " + hex(p.ofs) + " starts at " + hex(base) + ", the entry before it ends at " + hex((uint32_t)expectBase));
        expectBase = base + depth * 16;
    }

    // a chip with a CBTOP reset has no WFSYS_SW_RST_B, and the other way round
    check(); if ((c.cbtop != nullptr) != (c.wfsysRst == 0)) finding(N + ": cbtop and wfsysRst disagree (one reset path is expected)");
    if (c.cbtop) {
        const uint32_t regs[] = { c.cbtop->rguRst, c.cbtop->mcuOwnSet, c.cbtop->romcode, c.cbtop->remapReg, c.cbtop->semaOwn, c.cbtop->semaRep };
        for (uint32_t r : regs) { check(); if (r >= kBar) finding(N + ": CBTOP register " + hex(r) + " is not a BAR offset below 0x200000"); }
        check(); if (c.cbtop->romcodeIdle == 0) finding(N + ": CBTOP romcodeIdle is zero");
    }

    // capabilities
    check(); if (!c.bands || (c.bands & ~(MTK_BAND_2G | MTK_BAND_5G | MTK_BAND_6G))) finding(N + ": bands " + hex(c.bands) + " is empty or has an unknown bit");
    check(); if (c.nss < 1 || c.nss > 4) finding(N + ": nss " + std::to_string(c.nss) + " is outside 1 to 4");
    check(); if (c.maxBw > 5) finding(N + ": maxBw " + std::to_string(c.maxBw) + " is outside 0 to 5");
    check(); if (c.eht && !c.he) finding(N + ": EHT without HE");
    check(); if ((c.bands & MTK_BAND_6G) && !c.he) finding(N + ": 6 GHz without HE");

    // alt chip ids and the opt-in
    check(); if ((c.chipIdAlt != nullptr) != (c.nChipIdAlt != 0)) finding(N + ": chipIdAlt and nChipIdAlt disagree");
    for (uint8_t i = 0; i < c.nChipIdAlt && c.chipIdAlt; i++) {
        check(); if (c.chipIdAlt[i] == c.id) finding(N + ": chipIdAlt lists the chip's own id");
        for (uint8_t j = i + 1; j < c.nChipIdAlt; j++) { check(); if (c.chipIdAlt[i] == c.chipIdAlt[j]) finding(N + ": chipIdAlt lists " + hex(c.chipIdAlt[i]) + " twice"); }
    }
    check(); if (c.optInArg && !*c.optInArg) finding(N + ": the opt-in boot-arg is an empty string");
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: chips_test <MtkRegs.cpp> <driver source>...\n"); return 2; }
    std::string regs = readFile(argv[1]);
    if (regs.find("ofs >= m.size") != std::string::npos) lookupEdgeIsGreater = false;
    else if (regs.find("ofs > m.size") == std::string::npos) { fprintf(stderr, "chips_test: cannot find the window comparison in %s\n", argv[1]); return 2; }

    std::set<uint32_t> used;
    for (int i = 2; i < argc; i++) {
        std::set<uint32_t> h = hexLiterals(readFile(argv[i]));
        used.insert(h.begin(), h.end());
    }

    const MtkChip *rows = kChips;
    size_t n = sizeof kChips / sizeof kChips[0];
    // across rows
    for (size_t i = 0; i < n; i++)
        for (size_t j = i + 1; j < n; j++) {
            check(); if (rows[i].id == rows[j].id) finding(std::string(rows[i].name) + " and " + rows[j].name + " have the same chip id");
            check(); if (rows[i].name && rows[j].name && !strcmp(rows[i].name, rows[j].name)) finding(std::string(rows[i].name) + " is the name of two rows");
            for (const uint16_t *a = rows[i].pciIds; a && *a; a++)
                for (const uint16_t *b = rows[j].pciIds; b && *b; b++) { check(); if (*a == *b) finding("PCI ID " + hex(*a) + " is in both " + rows[i].name + " and " + rows[j].name); }
        }
    for (size_t i = 0; i < n; i++) checkChip(rows[i], used);
    // the lookup must find every row by each of its PCI IDs
    for (size_t i = 0; i < n; i++)
        for (const uint16_t *p = rows[i].pciIds; p && *p; p++) { check(); if (mtkChipForPci(*p) != &rows[i]) finding(std::string(rows[i].name) + ": mtkChipForPci(" + hex(*p) + ") does not return its own row"); }
    check(); if (mtkChipForPci(0x7000)) finding("mtkChipForPci(0x7000) returns a row, but no row lists that ID");
    check(); if (mtkChipForPci(0)) finding("mtkChipForPci(0) returns a row");

    int bad = 0, accepted = 0;
    for (const std::string &f : g_findings) {
        const Known *k = nullptr;
        for (const Known &c : kKnown) if (f == c.tag || f.compare(0, strlen(c.tag), c.tag) == 0) k = &c;
        if (k) { accepted++; g_seenKnown.insert(k->tag); if (getenv("CHIPS_VERBOSE")) printf("known: %s (%s)\n", f.c_str(), k->reason); continue; }
        printf("FAIL %s\n", f.c_str());
        bad++;
    }
    for (const Known &k : kKnown)
        if (!g_seenKnown.count(k.tag)) { printf("FAIL stale list entry, the finding is gone: %s\n", k.tag); bad++; }
    printf("chips: %d window end addresses alias the window before them (regAddr compares \"ofs > size\") and %d window start addresses are taken by it; the driver uses none of them\n", edgeAliases, shadowedStarts);
    printf("chips: %zu rows, %d checks, %d known findings with a reason, %d failed\n", n, g_checks, accepted, bad);
    return bad ? 1 : 0;
}
