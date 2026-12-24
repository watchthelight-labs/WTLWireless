// <wtl> project: wtlwireless | file: tests/bt/bt_host_test.cpp | author: watchthelight </wtl>
// SPDX-License-Identifier: ISC
// Host test for src/bt/WTLWirelessBt.cpp. The loader is compiled as it is, against the stubs in stub/ and the real firmware
// blob, and talks to FakeIntf, a scripted MT7925 that answers the vendor requests of btmtk. Time is fake: IOSleep returns at
// once and every deadline of the loader runs out in microseconds. Private members are opened up to look at the state.
#include "stub/kstub.h"
#include <string.h>
#include <functional>
#include <new>

std::atomic<bool> gFakeTime{true};
std::atomic<uint64_t> gNowNs{1000000000ull};
std::atomic<int> gThreadsRunning{0};
std::mutex gPropLock;

// the log append of the loader is one check, one memcpy and one length update: a slow memcpy widens the race window
static std::atomic<bool> gSlowCopy{false};
static void *slowMemcpy(void *d, const void *s, size_t n) {
    if (gSlowCopy && n > 100 && n < 200) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    return memcpy(d, s, n);
}
#define memcpy(d, s, n) slowMemcpy(d, s, n)
#define private public
#include "../../src/bt/WTLWirelessBt.cpp"
#undef private

static int fails;
#define CHECK(name, cond) do { bool ok_ = (cond); printf("%s %s\n", ok_ ? "ok  " : "FAIL", name); if (!ok_) fails++; } while (0)

// ---- the scripted chip ---------------------------------------------------------------------------------------------------------
struct Script {
    int silentFuncOn = 0;          // how many WMT FUNC_CTRL 1 commands get no event
    int silentFuncOff = 0;
    int funcOnLen = 9;             // event length of the FUNC_CTRL answer: 7 = header only, 9 = with a status word
    uint16_t funcOnStatus = 0x0404;
    bool preloaded = false;        // every section is already in RAM from the previous boot
    int otherEvents = 0;           // that many events of another command wait in front of the first FUNC_CTRL 1 answer
    bool rstDone = true;           // BT_MISC reports RST_DONE after a subsystem reset
};
struct World {
    Script s;
    std::map<uint32_t, uint32_t> reg;
    std::vector<std::string> specs;     // section specs seen, to tell the sections apart
    std::vector<bool> loaded;
    int cur = -1;
    std::vector<std::vector<uint8_t>> events;
    int funcOn = 0, funcOff = 0, resets = 0, queries = 0;
    std::mutex m;
};
static World W;

static void resetWorld(const Script &s) {
    std::lock_guard<std::mutex> g(W.m);
    W.s = s;
    W.reg.clear();
    W.reg[0x70010200] = 0x7925;
    W.specs.clear();
    W.loaded.assign(16, s.preloaded);
    W.cur = -1;
    W.events.clear();
    W.funcOn = W.funcOff = W.resets = W.queries = 0;
    gResetsThisBoot = 0;
    gFakeTime = true;
    OSMetaClass::registry().clear();
}

static void queue(uint8_t op, uint8_t flag, int len, uint16_t status = 0) {
    std::vector<uint8_t> e(len, 0);
    e[0] = 0xE4; e[1] = (uint8_t)(len - 2); e[3] = op; e[6] = flag;
    if (len >= 9) { e[7] = (uint8_t)(status >> 8); e[8] = (uint8_t)status; }
    W.events.push_back(e);
}

class FakeIntf : public IOUSBHostInterface {
public:
    StandardUSB::InterfaceDescriptor desc{9, 4, 0, 0};
    std::atomic<bool> freed{false};
    std::atomic<int> uaf{0};
    std::atomic<bool> blockOpen{false}, inOpen{false}, gate{false};
    int opened = 0;
    void release() override { if (--refs == 0) freed = true; }       // never deleted: a use after "free" stays visible
    const StandardUSB::InterfaceDescriptor *getInterfaceDescriptor() override { return &desc; }
    bool open(IOService *) override {
        if (freed) uaf++;
        if (blockOpen) {                                              // another client holds the interface: wait for the gate
            inOpen = true;
            while (!gate) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            inOpen = false;
            if (freed) uaf++;                                         // the worker came back from open into a freed provider
            return false;
        }
        opened++;
        return true;
    }
    void close(IOService *) override { if (freed) uaf++; }
    IOReturn deviceRequest(StandardUSB::DeviceRequest &r, void *buf, uint32_t &n, uint32_t) override {
        if (freed) uaf++;
        std::lock_guard<std::mutex> g(W.m);
        n = 0;
        uint32_t reg = ((uint32_t)r.wValue << 16) | r.wIndex;
        uint8_t *b = (uint8_t *)buf;
        if (r.bmRequestType == 0xC0 && r.bRequest == 0x63) {          // btmtk_usb_reg_read
            uint32_t v = W.reg[reg];
            memcpy(b, &v, 4); n = 4;
        } else if (r.bmRequestType == 0xDE && r.bRequest == 0x01) {   // uhw read
            uint32_t v = W.reg[reg];
            if (reg == 0x70002510 && W.s.rstDone && W.resets) v |= 0x100;
            memcpy(b, &v, 4); n = 4;
        } else if (r.bmRequestType == 0x5E && r.bRequest == 0x02) {   // uhw write
            uint32_t v; memcpy(&v, b, 4);
            W.reg[reg] = v;
            if (reg == 0x74000024) { W.resets++; W.loaded.assign(16, false); W.events.clear(); }   // the chip restarts
        } else if (r.bmRequestType == 0x20 && r.bRequest == 0x00 && r.wLength >= 8 && b[0] == 0x6F && b[1] == 0xFC) {   // WMT command
            uint8_t op = b[4], flag = b[7];
            uint16_t dlen = (uint16_t)((b[5] | b[6] << 8) - 1);
            if (op == 1 && flag == 0 && dlen == 53) {                              // PATCH_DWNLD query: 1 + the 52-byte section spec
                std::string spec((const char *)b + 9, 52);
                size_t i = 0;
                while (i < W.specs.size() && W.specs[i] != spec) i++;
                if (i == W.specs.size()) W.specs.push_back(spec);
                W.cur = (int)i;
                W.queries++;
                queue(1, W.loaded[i] ? 2 : 0, 7);
            } else if (op == 1) {                                     // a block of the section
                if (flag == 3 && W.cur >= 0) W.loaded[W.cur] = true;
                queue(1, 2, 7);
            } else if (op == 6 && dlen == 1) {                        // FUNC_CTRL
                if (b[8] == 1) {
                    W.funcOn++;
                    for (; W.s.otherEvents > 0; W.s.otherEvents--) queue(0x55, 0, 7);
                    if (W.s.silentFuncOn > 0) W.s.silentFuncOn--;
                    else queue(6, 0, W.s.funcOnLen, W.s.funcOnStatus);
                } else {
                    W.funcOff++;
                    if (W.s.silentFuncOff > 0) W.s.silentFuncOff--;
                    else queue(6, 0, 7);
                }
            }
        } else if (r.bmRequestType == 0xC0 && r.bRequest == 0x01 && r.wValue == 0x30) {   // WMT event read
            if (!W.events.empty()) {
                n = (uint32_t)W.events.front().size();
                memcpy(b, W.events.front().data(), n);
                W.events.erase(W.events.begin());
            }
        }
        return kIOReturnSuccess;
    }
};

static bool waitFor(std::function<bool()> f, int ms = 5000) {
    for (int i = 0; i < ms && !f(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return f();
}
static void waitWorkers() { waitFor([] { return gThreadsRunning == 0; }); }

// Start the driver on a fresh fake provider and wait for the worker; returns the driver, the provider is out.
static WTLWirelessBt *startAndWait(FakeIntf *&p) {
    p = new FakeIntf;
    WTLWirelessBt *bt = new WTLWirelessBt;
    bool ok = bt->start(p);
    if (!ok) return bt;
    waitWorkers();
    return bt;
}
static void finish(WTLWirelessBt *bt, FakeIntf *p) {
    bt->stop(p);
    bt->release();
}

int main() {
    // 1. a normal start: all sections sent, FUNC_CTRL answered, nothing reset
    {
        resetWorld(Script{});
        FakeIntf *p; WTLWirelessBt *bt = startAndWait(p);
        CHECK("normal start: ready", bt->prop("MtkBtState") == "ready");
        CHECK("normal start: no subsystem reset", W.resets == 0 && W.funcOn == 1);
        finish(bt, p);
    }
    // 2. FUNC_CTRL silent after a pass that sent every section (no section reused): reset and download again, as Linux does
    //    on a 7925 FUNC_CTRL timeout
    {
        Script s; s.silentFuncOn = 1;
        resetWorld(s);
        FakeIntf *p; WTLWirelessBt *bt = startAndWait(p);
        CHECK("silent FUNC_CTRL after a fresh download: subsystem reset", W.resets == 1);
        CHECK("silent FUNC_CTRL after a fresh download: ready after the second pass", bt->prop("MtkBtState") == "ready" && W.funcOn == 2);
        finish(bt, p);
    }
    // 3. the same with sections left over from the previous boot (the 0.2.3 case) keeps working
    {
        Script s; s.silentFuncOn = 1; s.preloaded = true;
        resetWorld(s);
        FakeIntf *p; WTLWirelessBt *bt = startAndWait(p);
        CHECK("silent FUNC_CTRL after reused sections: subsystem reset, ready", W.resets == 1 && bt->prop("MtkBtState") == "ready");
        finish(bt, p);
    }
    // 4. FUNC_CTRL silent every time: the budget ends it, with an error and not a loop
    {
        Script s; s.silentFuncOn = 100;
        resetWorld(s);
        FakeIntf *p; WTLWirelessBt *bt = startAndWait(p);
        CHECK("FUNC_CTRL never answers: gives up in error after the per-start reset budget", bt->prop("MtkBtState") == "error" && W.resets <= (int)kMaxResets);
        finish(bt, p);
    }
    // 5. what the registry says about the FUNC_CTRL answer: 7 bytes carry no status word
    {
        Script s; s.funcOnLen = 7;
        resetWorld(s);
        FakeIntf *p; WTLWirelessBt *bt = startAndWait(p);
        CHECK("header-only FUNC_CTRL answer: ready", bt->prop("MtkBtState") == "ready");
        CHECK("header-only FUNC_CTRL answer: length 7 published", bt->prop("MtkBtFuncCtrlLen") == "7");
        CHECK("header-only FUNC_CTRL answer: no status word invented", bt->prop("MtkBtFuncCtrlStatus") == "");
        finish(bt, p);
        Script t; t.funcOnLen = 9; t.funcOnStatus = 0x0404;
        resetWorld(t);
        bt = startAndWait(p);
        CHECK("FUNC_CTRL answer with a status word: published as it is", bt->prop("MtkBtFuncCtrlStatus") == std::to_string(0x0404) && bt->prop("MtkBtFuncCtrlLen") == "9");
        finish(bt, p);
    }
    // 5b. events of other commands in front of the answer: skipped with the same pause as an empty read, and not all logged
    {
        resetWorld(Script{});
        FakeIntf *p; WTLWirelessBt *bt = startAndWait(p);
        CHECK("other events: none in a normal start", !strstr(bt->log, "other event"));
        finish(bt, p);
        resetWorld(Script{});
        uint64_t plain = gNowNs.load();
        bt = startAndWait(p);
        plain = gNowNs.load() - plain;
        finish(bt, p);
        Script s; s.otherEvents = 100;
        resetWorld(s);
        uint64_t t0 = gNowNs.load();
        bt = startAndWait(p);
        uint64_t took = gNowNs.load() - t0;
        int lines = 0;
        for (const char *q = bt->log; (q = strstr(q, "other event")); q++) lines++;
        CHECK("other events: the answer behind them is still found", bt->prop("MtkBtState") == "ready" && W.funcOn == 1);
        CHECK("other events: at least 1 ms between two reads", took >= plain + 100 * 1000000ull);
        CHECK("other events: only the first few are logged", lines >= 1 && lines <= 4);
        finish(bt, p);
    }
    // 6. the log is written by the worker and by the power off thread
    {
        resetWorld(Script{});
        FakeIntf *p = new FakeIntf;
        p->blockOpen = true;                                          // the worker waits in open and says nothing meanwhile
        void *mem = calloc(1, sizeof(WTLWirelessBt) + 4096);          // room behind the object: an overflow must not hit the heap
        WTLWirelessBt *bt = new (mem) WTLWirelessBt;
        bt->start(p);
        waitFor([&] { return p->inOpen.load(); });
        bt->loglen = 1300;
        memset(bt->log, 'x', 1300);
        gSlowCopy = true;
        std::thread a([&] { bt->say("%0150d", 1); });
        std::thread b([&] { bt->say("%0150d", 2); });
        a.join(); b.join();
        gSlowCopy = false;
        CHECK("log: two writers near the end stay inside the buffer", bt->loglen < sizeof(bt->log));
        bt->stopping = true;
        p->gate = true;
        waitWorkers();
    }
    // 7. a second loader on the same interface: refused when the archived MtkBt class is registered
    {
        resetWorld(Script{});
        OSMetaClass::registry().push_back("MtkBt");
        FakeIntf *p = new FakeIntf;
        WTLWirelessBt *bt = new WTLWirelessBt;
        bool ok = bt->start(p);
        CHECK("MtkBt.kext loaded: start refuses", !ok);
        CHECK("MtkBt.kext loaded: MtkBtConflict set on the interface", p->prop("MtkBtConflict") != "");
        waitWorkers();
        CHECK("MtkBt.kext loaded: the interface is never opened", p->opened == 0 && W.queries == 0);
        resetWorld(Script{});
        FakeIntf *q; WTLWirelessBt *good = startAndWait(q);
        CHECK("no MtkBt class: starts and loads", good->prop("MtkBtState") == "ready" && q->prop("MtkBtConflict") == "");
        finish(good, q);
    }
    // 8. stop() while the worker waits for another client to let go of the interface (no 7925 seen yet)
    {
        resetWorld(Script{});
        gFakeTime = false;
        FakeIntf *p = new FakeIntf;
        p->blockOpen = true;
        WTLWirelessBt *bt = new WTLWirelessBt;
        bt->start(p);
        waitFor([&] { return p->inOpen.load(); });
        std::thread opener([&] { std::this_thread::sleep_for(std::chrono::milliseconds(300)); p->gate = true; });
        bt->stop(p);
        CHECK("stop() with the worker in open: waits until the worker is out of the interface", gThreadsRunning == 0 || !p->inOpen);
        p->release();                                                 // the owner of the provider lets go of it
        CHECK("provider is still alive while the driver exists", !p->freed);
        opener.join();
        waitWorkers();
        bt->release();
        CHECK("worker never touched the provider after it was freed", p->uaf == 0);
        CHECK("provider is released with the driver", p->freed);
        gFakeTime = true;
    }
    // 9. stop() with a worker that stays busy waits for it once, not twice (funcOff and waitForWorker share the 5 s)
    {
        resetWorld(Script{});
        FakeIntf *p = new FakeIntf;
        p->blockOpen = true;
        WTLWirelessBt *bt = new WTLWirelessBt;
        bt->start(p);
        waitFor([&] { return p->inOpen.load(); });
        bt->chipSeen = true;                                          // as if a 7925 had been seen: funcOff tries the lock too
        uint64_t t0 = gNowNs.load();
        std::thread opener([&] { std::this_thread::sleep_for(std::chrono::milliseconds(300)); p->gate = true; });
        bt->stop(p);
        uint64_t waitedMs = (gNowNs.load() - t0) / 1000000ull;
        CHECK("stop() with a busy worker: waits about 5 s at most, not 10", waitedMs >= 4900 && waitedMs <= 5500);
        opener.join();
        waitWorkers();
        p->release();
        bt->release();
        resetWorld(Script{});
        FakeIntf *q; WTLWirelessBt *good = startAndWait(q);
        uint64_t g0 = gNowNs.load();
        good->stop(q);
        CHECK("stop() with an idle worker: does not wait", (gNowNs.load() - g0) / 1000000ull < 1000);
        good->release();
    }
    printf("%s\n", fails ? "bt host test: FAILED" : "bt host test: all ok");
    return fails ? 1 : 0;
}

