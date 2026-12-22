// <wtl> project: wtlwireless | file: tests/hwtrace/checks.inc | author: watchthelight </wtl>
// Unit checks on the live core (hwtrace --checks). They run while the fake AP link is up (checksLinked) and right
// after the disconnect (checksLeft), and write CHECK ok / CHECK FAIL lines into the trace. run.sh fails on any FAIL.
// Every check that guards a fixed defect has a quiet twin (a frame or value that must change nothing).

static bool g_checks = false;
static int g_checkOk = 0, g_checkBad = 0;

static void check(bool ok, const char *what) {
    hw_trace("CHECK %s %s", ok ? "ok" : "FAIL", what);
    if (ok) g_checkOk++; else g_checkBad++;
}

// ---- TX status (PKT_TYPE_TXS): 16 byte header, 48 byte records (mt7925_rx_check, MT_TXS_HDR_SIZE 4, MT_TXS_SIZE 12 dwords)
namespace {
constexpr uint32_t kApWcid = 1;                  // AP_WCID in MtkJoin.cpp
struct TxsRec {
    uint32_t wcid = kApWcid, pid = 3, mode = 4, nss = 1, mcs = 9, bw = 2, fmt = 0, seq = 0, count = 0, ackErr = 0;
    bool stbc = false;
};
struct TxsPkt {
    std::vector<uint8_t> b;
    TxsPkt() : b(16, 0) {}
    TxsPkt &add(const TxsRec &r) {
        uint32_t w[12] = {};
        w[0] = (r.mcs & 0x3f) | (r.mode << 6) | (r.nss << 10) | (r.fmt << 23) | (r.ackErr << 16) | (r.bw << 29);
        w[1] = (r.seq << 20) | 0x14;               // SEQNO, TX power 20 dBm
        w[2] = (r.wcid << 16) | 100;               // WCID, TX_DELAY
        w[3] = (r.pid << 24) | (r.stbc ? 1u << 7 : 0);
        w[5] = r.fmt == 0 ? (r.count << 25) : (r.count << 24);
        size_t at = b.size();
        b.resize(at + 48);
        for (int i = 0; i < 12; i++) memcpy(&b[at + 4 * i], &w[i], 4);
        return *this;
    }
};
void feedTxs(Core *d, const TxsPkt &p) { d->txStatus(p.b.data(), (uint32_t)p.b.size()); }
}

static void checksLinked(Core *d) {
    // two records of the AP in one packet are both counted (a Connac2 walk, header 8 and stride 32, finds none)
    uint32_t r0 = d->txsRecords;
    TxsRec data;
    data.seq = 100;
    feedTxs(d, TxsPkt().add(data).add(data));
    check(d->txsRecords == r0 + 2, "txs: two records of the AP in one packet are counted");
    check(d->txsLast[2] >> 16 == kApWcid && d->txsNss[1] == 2, "txs: the record is read at its own offset");

    // quiet twins: another station, a format that is neither MPDU nor PPDU, and a packet that holds only the header
    r0 = d->txsRecords;
    TxsRec other = data;
    other.wcid = 7;
    TxsRec badFmt = data;
    badFmt.fmt = 2;
    feedTxs(d, TxsPkt().add(other).add(badFmt));
    feedTxs(d, TxsPkt());
    check(d->txsRecords == r0, "txs: other WCID, format 2 and an empty packet change nothing");

    // tx count: format 0 takes bits 29:25, format 1 takes 31:24
    uint32_t c0 = d->txsCountSum;
    TxsRec f0 = data, f1 = data;
    f0.count = 3;
    f1.fmt = 1;
    f1.count = 200;
    feedTxs(d, TxsPkt().add(f0));
    check(d->txsCountSum - c0 == 3, "txs: format 0 tx count from bits 29:25");
    c0 = d->txsCountSum;
    feedTxs(d, TxsPkt().add(f1));
    check(d->txsCountSum - c0 == 200, "txs: format 1 tx count from bits 31:24");

    // STBC halves the space-time streams: nss field 1 (two streams) with STBC is one stream
    uint32_t n0 = d->txsNss[0];
    TxsRec st = data;
    st.stbc = true;
    feedTxs(d, TxsPkt().add(st));
    check(d->txsNss[0] == n0 + 1, "txs: STBC halves the streams");
}

static void checksLeft(Core *) {
}
