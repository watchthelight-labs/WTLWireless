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

## Where the model guesses

Listed as GUESS in `model.cpp`: BAR0 size (2 MB), chip id and revision values, handshake latency (OWN_SYNC, WFSYS
reset done and N9 ready each flip on the second read), DMA engines never busy, plain registers read back what was
written, every UNI command accepted with a bare result event, EFUSE all zero (HW_TYPE encap 0), the AP always accepts
(AID 1), event layouts for NIC capability, ROC grant and scan done, three made-up networks. The engine only fetches
TX descriptors while TX_DMA_EN is set and only fills RX buffers while RX_DMA_EN is set.

## Firmware

The real firmware: `out/gen/MtkFirmware.c` (generated by the kext build, git-ignored). If it is missing, `build.sh`
generates it into `out/tests/hwtrace/fw/`. Firmware bytes appear only as hashes.

## Layout

`shim/` kernel and IOKit stand-ins (first on the include path, so the SDK kernel headers are never used; `prelude.h`
opens `private` so the harness can call driver internals), `model.*` the fake chip, `host_shim.cpp` trace sink, DMA
space and register routing, `trace_main.cpp` the scenario and function coverage (`functions-run.txt`,
`functions-not-run.txt`), `regmap_probe.inc` the register window probes.
