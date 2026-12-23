// <wtl> project: wtlwireless | file: tests/hwtrace/core_class.h | author: watchthelight </wtl>
// The driver class under test, as the harness sees it.
#ifndef HWTRACE_CORE_CLASS_H
#define HWTRACE_CORE_CLASS_H
#if __has_include("WTLWireless.hpp")
#include "WTLWireless.hpp"
typedef WTLWireless Core;
#define CORE_SCOPE "WTLWireless::"
#else   // a tree from before the rename (compare.sh with an older ref)
#include "MtkWlan.hpp"
typedef MtkWlan Core;
#define CORE_SCOPE "MtkWlan::"
#endif
extern const char *g_hw_phase;         // trace_main.cpp: the PHASE the scenario is in
extern bool g_hw_started;              // start() returned true (IOKit calls stop() only then)
bool hw_scenario(IOPCIDevice *pci, Core *d);   // the whole scenario, ends after stop(); true when the card came up
#endif
