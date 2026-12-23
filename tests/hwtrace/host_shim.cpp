// <wtl> project: wtlwireless | file: tests/hwtrace/host_shim.cpp | author: watchthelight </wtl>
// Host side of the shim headers: the trace sink, the DMA address space, and the register accessors that route
// BAR0 accesses into the device model.

#include "model.h"
#include "fault.h"
#include <cxxabi.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <hw_shim.h>
#include <sys/mman.h>
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif

namespace {
std::string g_out;
bool g_props = false;
struct Block { uint8_t *mem; uint32_t size; uint8_t *base; size_t span; };
std::map<uint32_t, Block> g_blocks;        // device address -> block
int g_live_dma = 0;
uint32_t g_nextIova = 0x20000000;          // fixed start, so device addresses are the same on every run
constexpr uint32_t BAR_LEN = 0x200000;     // GUESS: BAR0 of the MT7925 is 2 MB (regAddr() treats 0x200000 as the limit)
uint8_t *g_barMem = nullptr;
uint32_t g_pciCmd = 0;
uint64_t g_clock = 0;
uint32_t g_rand = 0;
std::map<std::string, std::string> g_propMap;
std::set<std::string> g_propSeen;      // every "key=value" the driver ever published, not only the last
std::string g_lastStep;
}
extern const char *g_hw_phase;

HwFault g_hwf;
int g_hw_live_objects = 0;
const std::map<std::string, std::string> &hw_props_map() { return g_propMap; }
const std::set<std::string> &hw_props_seen() { return g_propSeen; }

bool hw_fault(int kind, const char *fmt, ...) {
    int n = ++g_hwf.count[kind];
    bool hit = kind == g_hwf.kind && n == g_hwf.target;
    if (!hit && !g_hwf.record) return false;
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (g_hwf.record) g_hwf.labels[kind].push_back(std::string(buf) + " @" + g_hw_phase);
    if (hit) { g_hwf.fired = true; g_hwf.firedLabel = std::string(buf) + " @" + g_hw_phase; }
    return hit;
}

std::string hw_last_step() { return g_lastStep; }
// Names of the first driver functions on the stack. Not async-signal-safe, but the process is about to die anyway.
std::string hw_crash_where() {
    void *fr[24];
    int n = backtrace(fr, 24);
    std::string out;
    int shown = 0;
    for (int i = 0; i < n && shown < 4; i++) {
        Dl_info di;
        if (!dladdr(fr[i], &di) || !di.dli_sname) continue;
        int st = 0;
        char *dm = abi::__cxa_demangle(di.dli_sname, nullptr, nullptr, &st);
        std::string name = st == 0 && dm ? dm : di.dli_sname;
        free(dm);
        size_t p = name.find('(');
        if (p != std::string::npos) name.resize(p);
        if (name.compare(0, 3, "hw_") == 0 || name.find("onChildCrash") != std::string::npos || name.find("onCrash") != std::string::npos || name == "killpg" || name.compare(0, 6, "__rest") == 0) continue;
        out += (shown ? " < " : "") + name;
        shown++;
    }
    return out;
}

void hw_gone_note() { g_hwf.goneLabel = std::string(g_hw_phase) + " / " + g_lastStep; }
bool hw_gone() { return g_hwf.goneAfter >= 0 && g_hwf.accesses > g_hwf.goneAfter; }

void IOLog(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    g_hwf.logLines++;
    for (char *q = buf + strlen(buf); q > buf && (q[-1] == '\n' || q[-1] == '\r'); ) *--q = 0;
    g_hwf.log.insert(buf);
    if (g_hw_log) hw_trace("LOG %s", buf);   // --log: the driver's log lines in the trace
}

// A line is never cut: one longer than the stack buffer is formatted again into a string of the right size.
void hw_trace(const char *fmt, ...) {
    char buf[512];
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n >= (int)sizeof buf) {
        std::string big((size_t)n + 1, '\0');
        vsnprintf(&big[0], big.size(), fmt, ap2);
        g_out.append(big, 0, (size_t)n);
    } else if (n >= 0) {
        g_out += buf;
    }
    va_end(ap2);
    g_out += '\n';
}

void hw_unexpected(const char *what) { hw_trace("UNEXPECTED %s", what); }

uint16_t g_hw_pci_device = 0x7925;
bool g_hw_old_set = false;
uint16_t g_hw_chip = 0x7925;
int g_hw_chipid_raw = -1;
int g_hw_lnkctl = -1;
int g_hw_semget = -1;
bool g_hw_log = false;

static std::map<std::string, uint32_t> g_bootargs;
void hw_set_bootarg(const char *kv) {
    const char *eq = strchr(kv, '=');
    if (eq) g_bootargs[std::string(kv, (size_t)(eq - kv))] = (uint32_t)strtoul(eq + 1, nullptr, 0);
}
bool hw_bootarg(const char *key, uint32_t *val) {
    auto it = g_bootargs.find(key);
    if (it == g_bootargs.end()) return false;
    *val = it->second;
    return true;
}

const OSMetaClass *OSMetaClass::getMetaClassWithName(const OSSymbol *name) {
    static OSMetaClass old;
    return g_hw_old_set && name && name->s == "MtkWlan" ? &old : nullptr;
}

void hw_property(const char *key, const std::string &val) {
    g_propMap[key] = val;
    g_propSeen.insert(std::string(key) + "=" + val);
    if (!strcmp(key, "MtkState")) { g_lastStep = val; hw_trace("STEP %s", val.c_str()); }
    else if (g_props) hw_trace("PROP %s %s", key, val.c_str());
}

void hw_set_props(bool on) { g_props = on; }
const std::string &hw_trace_text() { return g_out; }

// Each block sits in its own reservation with no access rights around it (16 MB before, 256 MB behind), so a ring index
// that runs past the block, or a use of a freed block, is a SIGSEGV and not silent memory. The device addresses are the same as
// before: a bump allocator with a fixed start.
uint8_t *hw_dma_alloc(uint32_t size, uint32_t align, uint32_t *iova) {
    uint32_t a = (g_nextIova + align - 1) & ~(align - 1);
    const size_t page = 4096, before = 16u << 20, after = 256u << 20;
    size_t span = ((size_t)size + page - 1) & ~(page - 1);
    uint8_t *r = (uint8_t *)mmap(nullptr, before + span + after, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (r == (uint8_t *)MAP_FAILED || mprotect(r + before, span ? span : page, PROT_READ | PROT_WRITE)) { hw_trace("UNEXPECTED dma mmap failed"); abort(); }
    uint8_t *m = r + before;
    g_blocks[a] = { m, size, r, before + span + after };
    g_live_dma++;
    g_nextIova = a + size;
    *iova = a;
    return m;
}

void hw_dma_free(uint32_t iova) {
    auto it = g_blocks.find(iova);
    if (it == g_blocks.end()) { hw_trace("UNEXPECTED dma free of 0x%08x", iova); return; }
    mprotect(it->second.base, it->second.span, PROT_NONE);   // the address range stays reserved: a stale pointer cannot hit a new block
    g_blocks.erase(it);
    g_live_dma--;
}
int hw_live_dma() { return g_live_dma; }

uint8_t *hw_dma_host(uint32_t iova) {
    auto it = g_blocks.upper_bound(iova);
    if (it != g_blocks.begin()) {
        --it;
        if (iova - it->first < it->second.size) return it->second.mem + (iova - it->first);
    }
    hw_trace("UNEXPECTED dma address 0x%08x", iova);
    static uint8_t scratch[8192];
    return scratch;
}

uint8_t *hw_bar() {
    if (!g_barMem) g_barMem = (uint8_t *)calloc(1, BAR_LEN);
    return g_barMem;
}
uint32_t hw_bar_len() { return BAR_LEN; }

uint32_t hw_pci_cmd(uint32_t set, uint32_t clr) {
    g_pciCmd = (g_pciCmd | set) & ~clr;
    return g_pciCmd;
}

uint64_t hw_uptime() { return g_clock += 1000000; }

void IOSleep(unsigned ms) { hw_trace("SLEEP %ums", ms); }
void IODelay(unsigned us) { hw_trace("DELAY %uus", us); }

extern "C" {
uint32_t hw_rd32(const volatile void *base, uintptr_t off) {
    if (base == g_barMem && g_model) {
        g_hwf.accesses++;
        if (g_hwf.accesses == g_hwf.goneAfter + 1) hw_gone_note();
        if (hw_gone()) { if (++g_hwf.goneAccesses > HW_GONE_BUDGET) hw_fault_runaway(); return 0xffffffffu; }
        return g_model->read((uint32_t)off);
    }
    uint32_t v;
    memcpy(&v, (const uint8_t *)base + off, 4);
    return v;
}
void hw_wr32(volatile void *base, uintptr_t off, uint32_t val) {
    if (base == g_barMem && g_model) {
        g_hwf.accesses++;
        if (g_hwf.accesses == g_hwf.goneAfter + 1) hw_gone_note();
        if (hw_gone()) { if (++g_hwf.goneAccesses > HW_GONE_BUDGET) hw_fault_runaway(); return; }
        g_model->write((uint32_t)off, val);
        return;
    }
    memcpy((uint8_t *)base + off, &val, 4);
}
void read_random(void *buf, unsigned len) {
    uint8_t *p = (uint8_t *)buf;
    for (unsigned i = 0; i < len; i++) p[i] = (uint8_t)(g_rand++ * 37 + 11);
}
}
