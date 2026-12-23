// <wtl> project: wtlwireless | file: tests/bt/stub/kstub.h | author: watchthelight </wtl>
// SPDX-License-Identifier: ISC
// Just enough of IOKit, IOUSBHost and the kernel KPI to compile src/bt/WTLWirelessBt.cpp with the host compiler. The
// tests drive it through FakeIntf (a scripted MT7925) and fake time. Not a model of IOKit: only what the loader calls.
#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

typedef int IOReturn;
typedef int32_t SInt32;
typedef uint32_t UInt32;
typedef uint32_t IOOptionBits;
typedef size_t vm_size_t;
typedef int wait_result_t;
typedef int kern_return_t;
typedef void *thread_t;
enum { kIOReturnSuccess = 0, kIOReturnAborted = 1, kIOReturnNotOpen = 2, kIOReturnNoDevice = 3, kIOReturnError = 4 };
enum { kIODirectionIn = 1 };
enum { kIOMessageSystemWillPowerOff = 10, kIOMessageSystemWillRestart = 11 };
#define KERN_SUCCESS 0
#define OSDeclareDefaultStructors(c)
#define OSDefineMetaClassAndStructors(c, s)
#define OSDynamicCast(t, p) dynamic_cast<t *>(p)
#define OSSafeReleaseNULL(x) do { if (x) { (x)->release(); (x) = nullptr; } } while (0)

// ---- time: fake time makes IOSleep instant and keeps every deadline loop of the loader short -------------------------------
extern std::atomic<bool> gFakeTime;
extern std::atomic<uint64_t> gNowNs;
inline void clock_get_uptime(uint64_t *t) {
    *t = gFakeTime ? gNowNs.load() : (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch()).count();
}
inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
inline void IOSleep(unsigned ms) {
    if (gFakeTime) gNowNs += (uint64_t)ms * 1000000ull;
    else std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}
inline void IOLog(const char *, ...) {}
inline void *IOMallocZero(size_t n) { return calloc(1, n); }
inline void IOFree(void *p, size_t) { free(p); }
struct IOLock { std::mutex m; };
inline IOLock *IOLockAlloc() { return new IOLock; }
inline void IOLockFree(IOLock *l) { delete l; }
inline void IOLockLock(IOLock *l) { l->m.lock(); }
inline void IOLockUnlock(IOLock *l) { l->m.unlock(); }
inline bool IOLockTryLock(IOLock *l) { return l->m.try_lock(); }
inline SInt32 OSIncrementAtomic(volatile SInt32 *p) { return __atomic_fetch_add(p, 1, __ATOMIC_SEQ_CST); }

// ---- threads: kernel_thread_start runs the function on a detached std::thread; the tests wait on gThreadsRunning -------------
extern std::atomic<int> gThreadsRunning;
inline kern_return_t kernel_thread_start(void (*fn)(void *, wait_result_t), void *arg, thread_t *th) {
    gThreadsRunning++;
    std::thread([fn, arg] { fn(arg, 0); gThreadsRunning--; }).detach();
    *th = nullptr;
    return KERN_SUCCESS;
}
inline void thread_deallocate(thread_t) {}

// ---- libkern / IOKit objects -----------------------------------------------------------------------------------------------
class OSSymbol {
public:
    std::string name;
    static const OSSymbol *withCString(const char *s) { OSSymbol *o = new OSSymbol; o->name = s; return o; }
    void release() const { delete this; }
};
class OSMetaClass {
public:
    static std::vector<std::string> &registry() { static std::vector<std::string> r; return r; }
    static const OSMetaClass *getMetaClassWithName(const OSSymbol *s) {
        static OSMetaClass one;
        for (auto &n : registry()) if (n == s->name) return &one;
        return nullptr;
    }
};
class IONotifier {
public:
    void remove() { delete this; }
};
class IOService;
typedef IOReturn (*IOServiceInterestHandler)(void *, void *, UInt32, IOService *, void *, vm_size_t);

extern std::mutex gPropLock;
class IOService {
public:
    std::map<std::string, std::string> props;
    std::atomic<int> refs{1};
    virtual ~IOService() {}
    virtual bool start(IOService *) { return true; }
    virtual void stop(IOService *) {}
    virtual bool willTerminate(IOService *, IOOptionBits) { return true; }
    virtual void free() {}
    virtual bool isInactive() const { return false; }
    void retain() { refs++; }
    virtual void release() { if (--refs == 0) { free(); delete this; } }
    bool setProperty(const char *k, const char *v) { std::lock_guard<std::mutex> g(gPropLock); props[k] = v; return true; }
    bool setProperty(const char *k, unsigned long long v, unsigned) { std::lock_guard<std::mutex> g(gPropLock); props[k] = std::to_string(v); return true; }
    std::string prop(const char *k) { std::lock_guard<std::mutex> g(gPropLock); auto i = props.find(k); return i == props.end() ? "" : i->second; }
    void registerService() {}
    IONotifier *registerPrioritySleepWakeInterest(IOServiceInterestHandler, void *, void *) { return new IONotifier; }
};
class IOMemoryDescriptor { public: virtual ~IOMemoryDescriptor() {} };
class IOBufferMemoryDescriptor : public IOMemoryDescriptor {
public:
    std::vector<uint8_t> b;
    void *getBytesNoCopy() { return b.data(); }
    size_t getLength() { return b.size(); }
    void release() { delete this; }
};

// ---- USB host ----------------------------------------------------------------------------------------------------------------
namespace StandardUSB {
struct DeviceRequest { uint8_t bmRequestType, bRequest; uint16_t wValue, wIndex, wLength; };
struct InterfaceDescriptor { uint8_t bLength, bDescriptorType, bInterfaceNumber, bAlternateSetting; };
}
namespace IOUSBHostIOSource { enum { kAbortSynchronous = 1 }; }
struct IOUSBHostCompletion { void *owner; void (*action)(void *, void *, IOReturn, uint32_t); void *parameter; };
class IOUSBHostPipe {
public:
    IOReturn abort(int, IOReturn, void *) { return 0; }
    IOReturn clearStall(bool) { return 0; }
    IOReturn io(IOMemoryDescriptor *, uint32_t, IOUSBHostCompletion *, uint32_t) { return 0; }
    void release() {}
};
class IOUSBHostInterface : public IOService {
public:
    virtual bool open(IOService *) = 0;
    virtual void close(IOService *) = 0;
    virtual IOReturn deviceRequest(StandardUSB::DeviceRequest &, void *, uint32_t &, uint32_t) = 0;
    virtual const StandardUSB::InterfaceDescriptor *getInterfaceDescriptor() = 0;
    const void *getConfigurationDescriptor() { return nullptr; }
    IOUSBHostPipe *copyPipe(uint8_t) { return nullptr; }
    IOBufferMemoryDescriptor *createIOBuffer(int, uint32_t n) { auto *b = new IOBufferMemoryDescriptor; b->b.resize(n); return b; }
};
