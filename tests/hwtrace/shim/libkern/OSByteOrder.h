// <wtl> project: wtlwireless | file: tests/hwtrace/shim/libkern/OSByteOrder.h | author: watchthelight </wtl>
// The real header first (system headers pull it in), then the 32-bit accessors are redirected into the device model.
#ifndef HWTRACE_OSBYTEORDER_H
#define HWTRACE_OSBYTEORDER_H
#include <stdint.h>
#ifdef __APPLE__
#include_next <libkern/OSByteOrder.h>
#else                     // Linux host: the little-endian accessors the driver uses, without the macOS header
#include <string.h>
static inline void OSWriteLittleInt16(volatile void *base, uintptr_t off, uint16_t v) { memcpy((char *)(uintptr_t)base + off, &v, 2); }
static inline uint16_t OSReadLittleInt16(const volatile void *base, uintptr_t off) { uint16_t v; memcpy(&v, (const char *)(uintptr_t)base + off, 2); return v; }
#endif
#ifdef __cplusplus
extern "C" {
#endif
uint32_t hw_rd32(const volatile void *base, uintptr_t off);
void hw_wr32(volatile void *base, uintptr_t off, uint32_t val);
#ifdef __cplusplus
}
#endif
#define OSReadLittleInt32 hw_rd32
#define OSWriteLittleInt32 hw_wr32
#endif
