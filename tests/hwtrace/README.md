<!-- <wtl> project: wtlwireless | file: tests/hwtrace/README.md | author: watchthelight </wtl> -->
# hwtrace

Host-side proof tool for changes that must not alter what the WTLWireless core does to the hardware, such as moving chip constants
into the table in `MtkChip.cpp`. It compiles the driver's real sources on a Mac or a Linux host
(plain user space, clang, UBSan), runs the bring-up against a fake MT7925 and records every register access, MCU
message, firmware chunk, DMA ring setup and TX frame as one text line. Two versions of the driver source give the same
trace if and only if they do the same thing to the hardware (as far as the fake device can tell).

## Run

    tests/hwtrace/run.sh            # build, run twice, fail if the runs differ; trace in out/tests/hwtrace/trace.txt
    tests/hwtrace/compare.sh [ref]  # driver sources at ref (default HEAD, temporary git worktree) vs the working tree
    tests/hwtrace/selftest.sh       # mutates a scratch copy and checks each change shows up in the trace

All paths are relative to the driver folder (the one with the `Makefile`). Output goes to `out/tests/hwtrace/`. No sudo, no kernel, no network.
`compare.sh` prints `hwtrace: identical (N events)` or a unified diff and exits 1. The harness always comes from the
working tree; only the driver sources differ. The driver source list is read from the Makefile `SRCS`, so a new driver
file is picked up without touching the harness (WTLWirelessEth.cpp and MtkUserClient.cpp are left out).

## Trace format

`W 0x0d4208 0x00000001`, `R 0x0e0010 -> 0x00000004` (BAR0 offsets, after the driver's own remapping),
`MCU legacy|uni cid .. seq .. len .. hdr .. fnv ..` (payload hashed), `FWDL off .. len .. fnv ..` (firmware chunk),
`RING tx 15 base 0x.. cnt 32`, `SLEEP 1ms`, `DELAY 100us`, `PCI ..`, `STEP <driver step text>`, `PHASE ..`,
`TXDATA` (TX descriptor and frame hashes), `RXMCU` / `RXDATA` (what the model hands back). Device addresses come from a
fixed bump allocator. No host pointers, no timestamps. `hwtrace <file> --props` adds `PROP` lines (the registry
properties the driver publishes) for debugging. `--pcidev <hex>` makes the fake card report another PCI device ID;
`run.sh` uses an unlisted one (7000, in no mt76 PCI table) to check that a card without a chip table row gets no register access at all.
`--checks` runs the unit checks in `checks.inc` on the live core (TX status parsing, EDCA payload, per-link state and so on) and
writes `CHECK ok` / `CHECK FAIL` lines; `run.sh` fails on any FAIL. Each check that guards a fixed defect has a quiet twin that must change nothing.
The checks cover, among others, the group key counters (also from the key id in the receive descriptor), the ops table gate (also
before `start()`), and the channel switch and beacon loss decisions with `mtkcsa=1`. `--bootarg mtkfe=native` waits for the native front
end as the real boot does, so that the front end fallback thread call exists; `--stopbusy` then makes `stop()` find that call still running,
and `run.sh` requires its wait (600 steps of 100 ms, at most) in that run and in no other.
`--maxticks <n>` cuts every wait of the scenario (scan, join, country change) to n ticks; `run.sh` runs with 1 and checks that each
wait that cannot finish is reported as `UNEXPECTED ... did not finish`. `--longline` writes one 700 character line, to check that
no trace line is cut. `run.sh` also stops a run that lasts more than 120 s (needs `timeout`, or `gtimeout` from Homebrew coreutils)
and counts that as a failure.
`--chip 7927` makes the model behave like MT7927 silicon (CBTOP reset, RX rings 6/4/7), `--chipid <hex>` sets the raw CHIPID
word, `--lnkctl <hex>` gives the card a PCIe capability with that Link Control, `--bootarg k=v` sets a boot-arg.
`run.sh` checks that MT7927 without `mtk7927=1` is report only with zero register writes, that the opt-in run matches
`golden-mt7927.txt` (checked by `golden.py`; written from Linux mt76 master, a review aid, not proof on hardware), and
that the MT7925 trace does not change with `mtk7927=1`.
`--oldset` pretends the class of the older kext set (`MtkWlan`) is in the kernel too: the core must then publish
`MtkConflict` on the PCI device and touch nothing. `compare.sh` works across the rename from MtkWlan to WTLWireless (the
harness takes whichever class the tree under test has); against 0.13.0 the only changed line is the status text that
names the native front end.

## What it covers

Start (PCI command bits, BAR0, driver/firmware ownership, CHIPID gate), `hwStart` (WFSYS reset, DMA disable, five
rings, prefetch table, GLO_CFG, IRQ masks), patch and RAM download with the real firmware, `hwInit` (NIC capability,
EFUSE mode, MDP, per-band MAC init, DEV_INFO, domain, CLC, per-rate power, RTS, RX filter), one firmware scan, a join
of an open 5 GHz HT+VHT AP through the connection manager (BSS_INFO, STA_REC, EDCA, ROC, auth, assoc, link up), the
disconnect, a country change (non-FCC domain, CLC, SKU), the fixed register windows and the L1/L2 remap paths through
`rr`/`wr`, the supervisor `reload` (second `hwStart` over existing rings), `quiesce` and `stop`.

## What it does not cover

WPA2 (key code, 4-way handshake, `staKey`), data TX/RX and block ack (needs mbufs and a front end), the Ethernet and
native front ends and the user client (IOKit networking, not compiled), interrupt delivery, FLR, TX-free tokens,
timing and the real tick rate. Registry properties are not part of the default trace.
The DMA mapper is not modelled: the shims ignore the address width and the physical mask the driver asks for. `run.sh` checks
the two numbers in `MtkDma.cpp` instead (32 bit address space, physical mask below 4 GB), as text in the source.
The user client is checked as text as well: `call()` in `MtkUserClient.cpp` may name the core pointer once, because `stop()` clears it.

## Where the model guesses

Listed as GUESS in `model.cpp`: BAR0 size (2 MB), chip id and revision values, handshake latency (OWN_SYNC, WFSYS
reset done and N9 ready each flip on the second read), DMA engines never busy, plain registers read back what was
written, every UNI command accepted with a bare result event, EFUSE all zero (HW_TYPE encap 0), the AP always accepts
(AID 1), event layouts for NIC capability, ROC grant and scan done, three made-up networks. The engine only fetches
TX descriptors while TX_DMA_EN is set and only fills RX buffers while RX_DMA_EN is set.

## Fault injection

    out/tests/hwtrace/main/hwtrace --sweep tests/hwtrace/fault-accepted.txt [--stride n] [--list] [--cov file]
    out/tests/hwtrace/main/hwtrace trace.txt --fault alloc 4      # one case, by hand: the 4th allocation fails
    out/tests/hwtrace/main/hwtrace trace.txt --gone 40            # one case: from the 40th register access on the card is gone

`run.sh` runs the sweep with `--stride 7`: 1451 points, about 20 s on a desktop processor. `--stride 1` runs every gone point.
Several cases run at the same time, one per processor and at most 16. The report does not depend on that number.
`HWTRACE_FAULT_JOBS=n` sets it, `HWTRACE_FAULT_ONLY=alloc,gone` limits the kinds, and `HWTRACE_FAULT_TIMEOUT=n` sets the seconds
one case may take (20).

**fail-nth.** The scenario runs once without a fault and counts the places where the bring-up can fail. Then it runs once per place with
that one place failing, like the Linux fail-nth interface. Four kinds of place: `alloc` (work loop, BAR mapping, interrupt
registration, every step of every DMA block, timer), `wait` (a poll that never sees its bit once: ownership handshakes, WFSYS
reset, ROM code idle, N9 ready, a TX descriptor that is not fetched), `drop` (a firmware reply that does not come) and
`err` (a reply that says no). The count of each kind is printed by `--list`. The sweep covers the whole scenario, so the
reload path and the stop path are covered too. A faulted run is judged by its end state, not by the trace:

- a crash, a hang, or (in gone mode) a run that reads more than 400000 registers: failed (`CRASH`, `HANG`, `RUNAWAY`);
- an object or a DMA block still alive after the core and the PCI device are released, DMA still enabled in GLO_CFG after
  `stop()`, a line in the trace that the clean run does not have: failed (`leak-objects`, `leak-dma`, `dma-on-after-stop`, `unexpected`);
- the driver stopped and said so (`STOPPED`), brought itself up again (`RECOVERED`), went on and left a trace (`UP_NOTICED`:
  a failing step, a registry property or a log line the clean run does not have): passes;
- the driver went on and nothing is different (`UP_SILENT`) or stopped without a word (`STOPPED_SILENT`): failed, unless the
  case is in `fault-accepted.txt`.

`fault-accepted.txt` holds the cases that are accepted, one line each, with the reason. An entry that no case needs any more
fails a run at `--stride 1` with all kinds; a shorter run prints "stale list entries not checked". An entry for a defect that is open is marked OPEN DEFECT and comes out with the fix; there is none now.

**Gone.** From register access n on, every BAR read returns `0xffffffff`, writes are lost, and config space reads `0xffff`, as if
the card had been pulled or its link had dropped. Run for every n. The DMA blocks sit between inaccessible pages
(`mmap`), so an index that runs out of a ring is a `SIGSEGV` and not a silent overwrite, and a loop that never ends runs into the access budget.

**Chip table.** `chips.sh` (run by `run.sh`) builds `chips_test.cpp` against `MtkChip.cpp` and checks every row: unique
chip and PCI IDs, the firmware blobs, the fixed map (windows do not overlap on the bus or in the BAR, fit the BAR, resolve to
themselves through the same lookup as `regAddr`, and no address the driver uses sits on the edge of a window), RX ring numbers and
interrupt bits, the prefetch table (buffers laid end to end), the reset path, capabilities. A new row gets the checks without
a line of test code. Known findings are listed in `chips_test.cpp` with a reason and go stale the same way.

**Fixtures.** `fault-selftest.sh` and `chips-selftest.sh` give a scratch copy of the sources one deliberate defect and require
that it is caught: a leak on the allocation failure path, DMA left enabled by `stop()`, a poll that never ends, the open
`ringReset` defect with its list entry taken away, a chip row with a duplicate RX ring or a PCI ID shared by two rows.
An unmodified copy and a harmless change (a log text) must pass.

Not covered: FLR (the fake card offers no function level reset capability, so `pciFlr` returns false), frames the AP drops or delays, timing, interrupt delivery, a
card that comes back after going away, a fault in the second try of an operation (only one place fails per run).

## Firmware

The real firmware: `out/gen/MtkFirmware.c` (generated by the kext build, git-ignored). If it is missing, `build.sh`
generates it into `out/tests/hwtrace/fw/`. Firmware bytes appear only as hashes.

## Layout

`shim/` kernel and IOKit stand-ins (first on the include path, so the SDK kernel headers are never used; `prelude.h`
opens `private` so the harness can call driver internals), `model.*` the fake chip, `host_shim.cpp` trace sink, DMA
space and register routing, fault points and the gone mode, `fault.cpp` the sweep, `chips_test.cpp` the chip table checks, `trace_main.cpp` the scenario and function coverage (`functions-run.txt`,
`functions-not-run.txt`), `regmap_probe.inc` the register window probes.
