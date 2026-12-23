// <wtl> project: wtlwireless | file: tests/hwtrace/fault.cpp | author: watchthelight </wtl>
// Fault injection for the hwtrace harness. Two things are run against the real driver code and the fake MT7925:
//   fail-nth: every place where the bring-up can fail (an allocation, a wait that never ends, a firmware reply that does
//             not come, a firmware reply that says no) fails once, one run per place, like the Linux fail-nth interface;
//   gone:     from access n on the card has dropped off the bus (every read is all ones, writes are lost), for every n.
// Each run happens in a forked child (a crash or an endless loop of one case must not stop the sweep) and is judged:
//   no crash, no hang, no object or DMA block left after release, no DMA left enabled after stop(), nothing unexpected
//   in the trace, and for a fault, the driver either stopped and said so, or recovered, or the case is in the list of
//   accepted outcomes with a reason (fault-accepted.txt). Silence is not accepted.

#include "model.h"
#include "fault.h"
#include "core_class.h"
#include <hw_shim.h>
#include <errno.h>
#include <fnmatch.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <time.h>

static_assert(HW_F_KINDS == 4, "HwFault::count and labels hold four kinds");

namespace {
const char *const kKindName[] = { "alloc", "wait", "drop", "err" };
int g_baseObjects = 0;
int g_outFd = 1;

// What the clean run did, for the comparison with each faulted run
struct Ref {
    std::set<std::string> props, log;
    long accesses = 0;
    std::set<std::string> failSteps;
    int unexpected = 0, counts[HW_F_KINDS] = {};
    std::vector<std::string> labels[HW_F_KINDS];
    bool up = false;
} g_ref;

struct Eval {
    std::string outcome;
    std::vector<std::string> bad;
    std::string label, detail;
};

double now() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

std::vector<std::string> lines(const std::string &s) {
    std::vector<std::string> v;
    size_t p = 0;
    while (p < s.size()) {
        size_t e = s.find('\n', p);
        if (e == std::string::npos) e = s.size();
        v.push_back(s.substr(p, e - p));
        p = e + 1;
    }
    return v;
}

// STEP lines that say the bring-up stopped or failed. The clean run has one of its own (no Ethernet front end in the harness),
// so a run is judged by the failing steps the clean run does not have.
std::set<std::string> failSteps() {
    std::set<std::string> s;
    for (const std::string &l : lines(hw_trace_text()))
        if (l.compare(0, 5, "STEP ") == 0 && (l.find("fail") != std::string::npos || l.find(" stop") != std::string::npos ||
                                             l.find("partial") != std::string::npos || l.find("unresponsive") != std::string::npos))
            s.insert(l);
    return s;
}

// the first failing step the clean run does not have, "" when there is none
std::string newFailStep(const std::set<std::string> &ref) {
    for (const std::string &s : failSteps())
        if (!ref.count(s)) return s.substr(5);
    return "";
}

// UNEXPECTED lines other than the scenario's own "this wait did not end", which a fault is meant to cause
int countUnexpected() {
    int n = 0;
    for (const std::string &l : lines(hw_trace_text()))
        if (l.compare(0, 10, "UNEXPECTED") == 0 && l.compare(0, 16, "UNEXPECTED scan ") && l.compare(0, 16, "UNEXPECTED join ") &&
            l.compare(0, 19, "UNEXPECTED country ") && l.compare(0, 20, "UNEXPECTED coreJoin"))
            n++;
    return n;
}

Eval evaluate(IOPCIDevice *pci, Core *core, bool up) {
    Eval e;
    bool gone = g_hwf.goneAfter >= 0;
    bool dmaOn = !gone && g_model->dmaEnabled();
    core->release();
    pci->release();
    if (g_hw_live_objects != g_baseObjects) e.bad.push_back("leak-objects");
    if (hw_live_dma() != 0) e.bad.push_back("leak-dma");
    if (dmaOn) e.bad.push_back("dma-on-after-stop");
    if (countUnexpected() > g_ref.unexpected) e.bad.push_back("unexpected");
    if (gone) {
        e.label = g_hwf.goneLabel;
        e.outcome = g_hwf.accesses > g_hwf.goneAfter ? "GONE" : "NOT_REACHED";
        return e;
    }
    if (!g_hwf.fired) { e.outcome = "NOT_FIRED"; return e; }
    e.label = g_hwf.firedLabel;
    std::string failStep = newFailStep(g_ref.failSteps);
    bool recovered = hw_props_map().count("MtkAttachRecover") != 0;   // bringUp ran its second try
    std::string newProp, newLog;
    for (const std::string &p : hw_props_seen()) if (!g_ref.props.count(p)) { newProp = p; break; }
    for (const std::string &l : g_hwf.log) if (!g_ref.log.count(l)) { newLog = l; break; }
    bool propsDiffer = hw_props_seen() != g_ref.props || !newProp.empty(), logDiffer = g_hwf.log != g_ref.log;
    e.detail = !failStep.empty() ? failStep : !g_hw_started ? "start() returned false" : !newProp.empty() ? "property " + newProp :
               !newLog.empty() ? "log: " + newLog : propsDiffer ? "a property is missing" : logDiffer ? "a log line is missing" : "no difference";
    if (!up) e.outcome = !failStep.empty() || !g_hw_started ? "STOPPED" : "STOPPED_SILENT";
    else if (recovered) e.outcome = "RECOVERED";
    else if (!failStep.empty() || propsDiffer || logDiffer) e.outcome = "UP_NOTICED";
    else e.outcome = "UP_SILENT";
    return e;
}

std::string join(const std::vector<std::string> &v) {
    std::string s;
    for (size_t i = 0; i < v.size(); i++) s += (i ? "," : "") + v[i];
    return s.empty() ? "-" : s;
}

void putLine(const std::string &s) {
    std::string l = s + "\n";
    size_t off = 0;
    while (off < l.size()) {
        ssize_t w = write(g_outFd, l.data() + off, l.size() - off);
        if (w <= 0) break;
        off += (size_t)w;
    }
}

void putResult(const Eval &e) { putLine("RESULT " + e.outcome + " " + join(e.bad) + " | " + e.label + " | " + e.detail); }

const char *whereNow() { return g_hwf.goneAfter >= 0 ? g_hwf.goneLabel.c_str() : g_hwf.firedLabel.c_str(); }

void onChildCrash(int sig) {
    char b[800];
    int n = snprintf(b, sizeof b, "RESULT %s %s | %s | in %s\n", sig == SIGALRM ? "HANG" : "CRASH", sig == SIGALRM ? "hang" : "crash", whereNow(), hw_crash_where().c_str());
    if (n > 0) { ssize_t w = write(g_outFd, b, (size_t)n); (void)w; }
    _exit(3);
}

// One scenario with the objects around it, as main() makes them. Returns the evaluation of the run.
Eval runScenarioOnce() {
    fault_begin();
    g_model = new Mt7925Model;
    IOPCIDevice *pci = new IOPCIDevice;
    Core *d = new Core;
    d->init();
    bool up = hw_scenario(pci, d);
    return evaluate(pci, d, up);
}

// The clean run: how many points of each kind there are, what the driver publishes, how many accesses it makes
void referenceChild() {
    g_hwf.record = true;
    fault_begin();
    g_model = new Mt7925Model;
    IOPCIDevice *pci = new IOPCIDevice;
    Core *d = new Core;
    d->init();
    bool up = hw_scenario(pci, d);
    putLine("REF up " + std::to_string(up) + " accesses " + std::to_string(g_hwf.accesses) + " unexpected " + std::to_string(countUnexpected()));
    for (const std::string &l : g_hwf.log) putLine("LOG " + l);
    for (const std::string &s : failSteps()) putLine("FAILSTEP " + s);
    for (int k = 0; k < HW_F_KINDS; k++)
        for (const std::string &l : g_hwf.labels[k]) putLine(std::string("LABEL ") + kKindName[k] + " " + l);
    for (const std::string &p : hw_props_seen()) {
        std::string v = p;
        for (char &c : v) if (c == '\n') c = ' ';
        putLine("PROP " + v);
    }
    Eval e = evaluate(pci, d, up);
    putLine("CLEAN " + join(e.bad));
}

struct Child {
    pid_t pid;
    int fd;          // what the child writes
    size_t index;    // which case it runs
};

// Run fn in a child with its output on a pipe
Child startChild(void (*fn)(void *), void *arg, int timeoutSec) {
    int fds[2];
    if (pipe(fds)) { perror("pipe"); exit(2); }
    pid_t pid = fork();
    if (pid < 0) { perror("fork"); exit(2); }
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1);
        dup2(fds[1], 2);
        close(fds[1]);
        g_outFd = 1;
        for (int s : { SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE, SIGTRAP, SIGALRM }) signal(s, onChildCrash);
        alarm((unsigned)timeoutSec);
        fn(arg);
        _exit(0);
    }
    close(fds[1]);
    return { pid, fds[0], 0 };
}

// One read of what a child wrote; false at its end (the child is collected then)
bool readChild(const Child &c, std::string &out) {
    char buf[4096];
    ssize_t n = read(c.fd, buf, sizeof buf);
    if (n > 0) { out.append(buf, (size_t)n); return true; }
    if (n < 0 && errno == EINTR) return true;
    close(c.fd);
    waitpid(c.pid, nullptr, 0);
    return false;
}

std::string inChild(void (*fn)(void *), void *arg, int timeoutSec) {
    std::string out;
    Child c = startChild(fn, arg, timeoutSec);
    while (readChild(c, out)) {}
    return out;
}

// How many cases run at the same time: one per processor, at most 16. HWTRACE_FAULT_JOBS=n sets it.
size_t caseJobs() {
    const char *e = getenv("HWTRACE_FAULT_JOBS");
    long n = e ? atol(e) : sysconf(_SC_NPROCESSORS_ONLN);
    return n < 1 ? 1 : n > 16 && !e ? 16 : (size_t)n;
}

const char *g_covPath = nullptr;

void caseChild(void *) {
    Eval e = runScenarioOnce();
    if (g_covPath) hw_cov_append(g_covPath);
    putResult(e);
}

void refChild(void *) { referenceChild(); if (g_covPath) hw_cov_append(g_covPath); }

// Run the cases of one kind (HW_F_KINDS: gone) at the points given, each in its own child, several at a time. The results
// come back in the order of the points, so the report is the same however many run at once.
std::vector<std::string> runCases(int kind, const std::vector<long> &at, int timeoutSec) {
    std::vector<std::string> out(at.size());
    std::vector<Child> running;
    const size_t most = caseJobs();
    size_t next = 0;
    while (next < at.size() || !running.empty()) {
        for (; next < at.size() && running.size() < most; next++) {
            g_hwf = HwFault();
            if (kind == HW_F_KINDS) g_hwf.goneAfter = at[next];
            else { g_hwf.kind = kind; g_hwf.target = (int)at[next]; }
            Child c = startChild(caseChild, nullptr, timeoutSec);
            c.index = next;
            running.push_back(c);
        }
        std::vector<pollfd> p;
        for (const Child &c : running) p.push_back({ c.fd, POLLIN, 0 });
        if (poll(p.data(), (nfds_t)p.size(), -1) < 0) {
            if (errno == EINTR) continue;
            perror("poll");
            exit(2);
        }
        for (size_t i = running.size(); i-- > 0;)
            if (p[i].revents && !readChild(running[i], out[running[i].index])) running.erase(running.begin() + (long)i);
    }
    return out;
}

// ---------------------------------------------------------------- the list of accepted outcomes

struct Accept {
    std::string kind, glob, reason;
    std::set<std::string> tokens;
    int line = 0, matched = 0, used = 0;
};

bool loadAccepted(const char *path, std::vector<Accept> &out) {
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "hwtrace: cannot read %s\n", path); return false; }
    char buf[1024];
    int ln = 0;
    bool ok = true;
    while (fgets(buf, sizeof buf, f)) {
        ln++;
        std::string s = buf;
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        if (s.empty() || s[0] == '#') continue;
        std::vector<std::string> p;
        size_t at = 0;
        for (int i = 0; i < 3; i++) {
            size_t e = s.find(" | ", at);
            if (e == std::string::npos) break;
            p.push_back(s.substr(at, e - at));
            at = e + 3;
        }
        p.push_back(s.substr(at));
        if (p.size() != 4 || p[3].size() < 10) { fprintf(stderr, "%s:%d: want 'kind | label pattern | outcomes | reason'\n", path, ln); ok = false; continue; }
        Accept a;
        a.kind = p[0]; a.glob = p[1]; a.reason = p[3]; a.line = ln;
        size_t q = 0;
        while (q <= p[2].size()) {
            size_t e = p[2].find(',', q);
            if (e == std::string::npos) e = p[2].size();
            if (e > q) a.tokens.insert(p[2].substr(q, e - q));
            q = e + 1;
        }
        out.push_back(a);
    }
    fclose(f);
    return ok;
}

struct Totals {
    int points = 0, passed = 0, accepted = 0, failed = 0;
    std::map<std::string, int> byOutcome;
};
}  // namespace

int hw_fault_kind(const char *name) {
    for (int k = 0; k < HW_F_KINDS; k++)
        if (!strcmp(name, kKindName[k])) return k;
    return -2;
}

void fault_begin() { g_baseObjects = g_hw_live_objects; }

void hw_fault_runaway() {
    Eval e;
    e.outcome = "RUNAWAY";
    e.bad.push_back("runaway");
    e.label = whereNow();
    putResult(e);
    _exit(4);
}

// hwtrace <trace> --fault kind n | --gone n: the same judgement as the sweep, as lines in the trace
void fault_trace_report(IOPCIDevice *pci, void *core, bool up) {
    if (g_hwf.goneAfter >= 0) hw_trace("FAULT gone after %ld accesses, %ld made, at %s", g_hwf.goneAfter, g_hwf.accesses, g_hwf.goneLabel.c_str());
    else hw_trace("FAULT %s %d %s: %s", kKindName[g_hwf.kind], g_hwf.target, g_hwf.fired ? "fired" : "not fired", g_hwf.firedLabel.c_str());
    long logs = g_hwf.logLines;
    size_t steps = failSteps().size();
    bool dmaOn = g_hwf.goneAfter < 0 && g_model->dmaEnabled();
    ((Core *)core)->release();
    pci->release();
    hw_trace("CHECK up %d step failures %zu log lines %ld objects left %d dma blocks left %d dma enabled after stop %d", up, steps, logs,
             g_hw_live_objects - g_baseObjects, hw_live_dma(), dmaOn);
}

int fault_sweep(const char *acceptedFile, bool listOnly, int stride, const char *covPath) {
    g_covPath = covPath;
    if (covPath) { FILE *z = fopen(covPath, "w"); if (z) fclose(z); }
    std::vector<Accept> acc;
    if (!loadAccepted(acceptedFile, acc)) return 2;
    if (stride < 1) stride = 1;
    const bool verbose = getenv("HWTRACE_FAULT_VERBOSE") != nullptr;
    // HWTRACE_FAULT_ONLY=alloc,gone runs only those kinds (the fixtures use it); HWTRACE_FAULT_TIMEOUT is the seconds one case may take
    const char *only = getenv("HWTRACE_FAULT_ONLY");
    const int caseTimeout = getenv("HWTRACE_FAULT_TIMEOUT") ? atoi(getenv("HWTRACE_FAULT_TIMEOUT")) : 20;
    auto wanted = [&](const char *kind) { return !only || strstr(only, kind) != nullptr; };
    double t0 = now();

    std::string out = inChild(refChild, nullptr, 60);
    for (const std::string &l : lines(out)) {
        if (l.compare(0, 4, "REF ") == 0) {
            int up = 0;
            long acs = 0;
            int un = 0;
            if (sscanf(l.c_str(), "REF up %d accesses %ld unexpected %d", &up, &acs, &un) == 3) {
                g_ref.up = up; g_ref.accesses = acs; g_ref.unexpected = un;
            }
        } else if (l.compare(0, 4, "LOG ") == 0) {
            g_ref.log.insert(l.substr(4));
        } else if (l.compare(0, 9, "FAILSTEP ") == 0) {
            g_ref.failSteps.insert(l.substr(9));
        } else if (l.compare(0, 6, "LABEL ") == 0) {
            size_t sp = l.find(' ', 6);
            int k = hw_fault_kind(l.substr(6, sp - 6).c_str());
            if (k >= 0) { g_ref.labels[k].push_back(l.substr(sp + 1)); g_ref.counts[k]++; }
        } else if (l.compare(0, 5, "PROP ") == 0) {
            g_ref.props.insert(l.substr(5));
        } else if (l.compare(0, 6, "CLEAN ") == 0 && l != "CLEAN -") {
            fprintf(stderr, "hwtrace: the run without a fault is not clean: %s\n", l.c_str());
            return 1;
        }
    }
    if (!g_ref.accesses || !g_ref.up) { fprintf(stderr, "hwtrace: reference run failed\n%s", out.c_str()); return 1; }
    double tRef = now() - t0;
    if (listOnly) {
        for (int k = 0; k < HW_F_KINDS; k++)
            for (size_t i = 0; i < g_ref.labels[k].size(); i++) printf("%s %zu %s\n", kKindName[k], i + 1, g_ref.labels[k][i].c_str());
        printf("gone 0..%ld register accesses\n", g_ref.accesses);
        return 0;
    }

    Totals tot;
    std::vector<std::string> failures;
    auto judge = [&](const char *kind, int n, const std::string &raw) {
        tot.points++;
        // RESULT <outcome> <bad,..> | <label>
        std::string outcome = "NO_RESULT", bad = "-", label = "?", detail, note;
        for (const std::string &l : lines(raw)) {
            if (l.compare(0, 7, "RESULT ") == 0) {
                size_t bar = l.find(" | ");
                std::string head = l.substr(7, bar == std::string::npos ? std::string::npos : bar - 7);
                if (bar != std::string::npos) {
                    label = l.substr(bar + 3);
                    size_t b2 = label.find(" | ");
                    if (b2 != std::string::npos) { detail = label.substr(b2 + 3); label.resize(b2); }
                }
                size_t sp = head.find(' ');
                outcome = head.substr(0, sp);
                if (sp != std::string::npos) bad = head.substr(sp + 1);
            } else if (note.empty() && !l.empty()) note = l;
        }
        tot.byOutcome[std::string(kind) + " " + outcome]++;
        // what is wrong with this case
        std::set<std::string> problems;
        bool isGone = !strcmp(kind, "gone");
        if (outcome != "STOPPED" && outcome != "RECOVERED" && outcome != "UP_NOTICED" && !(isGone && outcome == "GONE")) problems.insert(outcome);
        if (bad != "-") {
            size_t q = 0;
            while (q < bad.size()) {
                size_t e = bad.find(',', q);
                if (e == std::string::npos) e = bad.size();
                problems.insert(bad.substr(q, e - q));
                q = e + 1;
            }
        }
        std::string subject = label + " => " + detail;
        if (verbose) printf("%s %d %s -> %s %s\n", kind, n, subject.c_str(), outcome.c_str(), bad.c_str());
        if (problems.empty()) { tot.passed++; return; }
        std::set<std::string> left = problems;
        for (Accept &a : acc) {
            if (a.kind != kind || fnmatch(a.glob.c_str(), subject.c_str(), 0)) continue;
            a.matched++;
            bool needed = false;
            for (const std::string &t : a.tokens)
                if (left.erase(t)) needed = true;
            if (needed) a.used++;
        }
        if (left.empty()) { tot.accepted++; return; }
        tot.failed++;
        std::string l;
        for (const std::string &t : left) l += (l.empty() ? "" : ",") + t;
        std::string msg = std::string(kind) + " " + std::to_string(n) + " [" + subject + "]: " + l + (note.empty() ? "" : "  (" + note + ")");
        failures.push_back(msg);
    };

    for (int k = 0; k < HW_F_KINDS; k++) {
        if (!wanted(kKindName[k])) continue;
        double tk = now();
        std::vector<long> at;
        for (int n = 1; n <= g_ref.counts[k]; n++) at.push_back(n);
        std::vector<std::string> res = runCases(k, at, caseTimeout);
        for (size_t i = 0; i < at.size(); i++) judge(kKindName[k], (int)at[i], res[i]);
        printf("fault sweep: %-5s %4d points, %.1f s\n", kKindName[k], g_ref.counts[k], now() - tk);
        fflush(stdout);
    }
    double tg = now();
    std::vector<long> gone;
    for (long n = 0; wanted("gone") && n < g_ref.accesses; n += stride) gone.push_back(n);
    std::vector<std::string> goneRes = runCases(HW_F_KINDS, gone, caseTimeout);
    for (size_t i = 0; i < gone.size(); i++) judge("gone", (int)gone[i], goneRes[i]);
    printf("fault sweep: gone  %4zu points (every %d of %ld register accesses), %.1f s\n", gone.size(), stride, g_ref.accesses, now() - tg);

    // the list: an entry that no case needs is a note that has become wrong
    int stale = 0;
    for (const Accept &a : acc)
        if (!a.used && stride == 1 && !only) {
            printf("stale entry %s:%d: %s | %s | nothing needs it (%d cases match)\n", acceptedFile, a.line, a.kind.c_str(), a.glob.c_str(), a.matched);
            stale++;
        }
    for (const auto &kv : tot.byOutcome) printf("  %-28s %d\n", kv.first.c_str(), kv.second);
    for (const std::string &f : failures) printf("FAIL %s\n", f.c_str());
    // the stale check needs every point (stride 1, all kinds); a shorter run says so instead of printing 0
    char staleText[64];
    if (stride == 1 && !only) snprintf(staleText, sizeof staleText, "%d stale list entries", stale);
    else snprintf(staleText, sizeof staleText, "stale list entries not checked");
    printf("fault sweep: %d points, %d clean, %d accepted with a reason, %d failed, %s; %.1f s (reference run %.2f s)\n", tot.points,
           tot.passed, tot.accepted, tot.failed, staleText, now() - t0, tRef);
    return tot.failed || stale ? 1 : 0;
}
