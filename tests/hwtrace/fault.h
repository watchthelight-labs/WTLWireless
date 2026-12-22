// <wtl> project: wtlwireless | file: tests/hwtrace/fault.h | author: watchthelight </wtl>
// State shared by the shim, the model and the fault sweep (fault.cpp). See README.md, "Fault injection".
#ifndef HWTRACE_FAULT_H
#define HWTRACE_FAULT_H

#include <map>
#include <set>
#include <string>
#include <vector>

struct HwFault {
    // fail-nth: fault point number `target` of kind `kind` fails (kind -1: none; record: keep a label for every point)
    int kind = -1, target = 0;
    bool record = false, fired = false;
    int count[4] = {};                 // HW_F_KINDS
    std::string firedLabel;
    std::vector<std::string> labels[4];
    // device gone: every BAR0 access after the first `goneAfter` reads all ones and writes nothing (-1: never)
    long goneAfter = -1, accesses = 0, goneAccesses = 0;
    long logLines = 0;                 // IOLog calls
    std::set<std::string> log;         // and their text
    std::string goneLabel;             // phase and last step when the card went
};
extern HwFault g_hwf;
constexpr long HW_GONE_BUDGET = 400000;   // accesses a driver may make to a card that is gone before the run counts as endless
void hw_fault_runaway();               // fault.cpp: report RUNAWAY and end the run
const std::map<std::string, std::string> &hw_props_map();   // every registry property the driver set, last value
const std::set<std::string> &hw_props_seen();               // every key=value it set at any time
int hw_live_dma();
const std::string &hw_trace_text();
std::string hw_crash_where();          // the driver functions on the stack of a crash, innermost first (call from a signal handler)

class IOPCIDevice;
int hw_fault_kind(const char *name);   // "alloc", "wait", "drop", "err" -> HW_F_*, else -2
void fault_begin();                    // before the scenario: remember how many objects are alive
void fault_trace_report(IOPCIDevice *pci, void *core, bool up);   // single run with a fault: FAULT and CHECK lines in the trace
int fault_sweep(const char *acceptedFile, bool listOnly, int stride, const char *covPath);   // the sweep, returns the exit code
void hw_cov_append(const char *path);                // the functions run so far, appended to a file (trace_main.cpp)
void hw_gone_note();                   // host_shim.cpp: the first access of a gone card, labels the case
std::string hw_last_step();

#endif
