// Tests for the store of transactions whose inputs are not yet known.
#include <boost/test/unit_test.hpp>

#include "main.h"
#include "net.h"

extern std::map<uint256, CTransaction> mapOrphanTransactions;
extern std::map<uint256, std::set<uint256> > mapOrphanTransactionsByPrev;
extern unsigned int LimitOrphanTxSize(unsigned int nMaxOrphans);

namespace {

// A network group for each n (the store only compares them).
std::vector<unsigned char> TestSource(unsigned int n)
{
    std::vector<unsigned char> vSource;
    vSource.push_back(1);
    vSource.push_back((n >> 16) & 0xff);
    vSource.push_back((n >> 8) & 0xff);
    vSource.push_back(n & 0xff);
    return vSource;
}

// A small standard transaction spending an output nobody has.
CTransaction TestOrphan()
{
    CTransaction tx;
    tx.vin.resize(1);
    tx.vin[0].prevout = COutPoint(GetRandHash(), 0);
    tx.vin[0].scriptSig = CScript() << std::vector<unsigned char>(72, 1);
    tx.vout.resize(1);
    tx.vout[0].nValue = COIN;
    uint256 r = GetRandHash();
    tx.vout[0].scriptPubKey.SetDestination(CKeyID(uint160(std::vector<unsigned char>(r.begin(), r.begin() + 20))));
    return tx;
}

// Adds n orphans from vSource; returns their hashes, oldest first.
std::vector<uint256> AddOrphans(unsigned int n, const std::vector<unsigned char>& vSource)
{
    std::vector<uint256> vHash;
    for (unsigned int i = 0; i < n; i++)
    {
        CTransaction tx = TestOrphan();
        BOOST_REQUIRE(AddOrphanTx(tx, vSource));
        vHash.push_back(tx.GetHash());
    }
    return vHash;
}

unsigned int CountHeld(const std::vector<uint256>& vHash)
{
    unsigned int n = 0;
    for (unsigned int i = 0; i < vHash.size(); i++)
        n += mapOrphanTransactions.count(vHash[i]);
    return n;
}

void ReceiveAndProcess(CNode& node, const char* pszCommand, const CDataStream& ssPayload)
{
    CDataStream ssMsg(SER_NETWORK, PROTOCOL_VERSION);
    CMessageHeader hdr(pszCommand, ssPayload.size());
    uint256 hash = Hash(ssPayload.begin(), ssPayload.end());
    memcpy(&hdr.nChecksum, &hash, sizeof(hdr.nChecksum));
    ssMsg << hdr;
    ssMsg.write(&ssPayload[0], ssPayload.size());
    std::string strMsg = ssMsg.str();
    BOOST_REQUIRE(node.ReceiveMsgBytes(strMsg.data(), strMsg.size()));
    ProcessMessages(&node);
}

struct OrphanTxSetup
{
    OrphanTxSetup()
    {
        LOCK(cs_main);
        ClearOrphanTx();
    }
    ~OrphanTxSetup()
    {
        LOCK(cs_main);
        ClearOrphanTx();
        SetMockTime(0);
    }
};

} // namespace

BOOST_FIXTURE_TEST_SUITE(orphantx_tests, OrphanTxSetup)

// A full store takes room from the source holding the most; when that is the
// sender, from the sender's own. A random one gives way, not the newest.
BOOST_AUTO_TEST_CASE(orphan_tx_full_takes_from_largest_source)
{
    LOCK(cs_main);
    std::vector<uint256> vA = AddOrphans(MAX_ORPHAN_TRANSACTIONS, TestSource(1));
    BOOST_REQUIRE_EQUAL(mapOrphanTransactions.size(), MAX_ORPHAN_TRANSACTIONS);

    std::vector<uint256> vB = AddOrphans(100, TestSource(2));
    BOOST_CHECK_EQUAL(CountHeld(vB), 100U);
    BOOST_CHECK_EQUAL(GetOrphanTxCount(TestSource(1)), MAX_ORPHAN_TRANSACTIONS - 100);
    // Not newest first: nearly all of A's last 100 are still held.
    std::vector<uint256> vANewest(vA.end() - 100, vA.end());
    BOOST_CHECK_GT(CountHeld(vANewest), 50U);

    // A still holds the most: its next one is held, in place of one of A's own.
    std::vector<uint256> vMore = AddOrphans(1, TestSource(1));
    BOOST_CHECK_EQUAL(CountHeld(vMore), 1U);
    BOOST_CHECK_EQUAL(GetOrphanTxCount(TestSource(1)), MAX_ORPHAN_TRANSACTIONS - 100);
    BOOST_CHECK_EQUAL(CountHeld(vB), 100U);
    BOOST_CHECK_EQUAL(mapOrphanTransactions.size(), MAX_ORPHAN_TRANSACTIONS);
}

// Sources holding the same share stay apart: each one's new orphans take the
// place of its own, so one source cannot push out another, or be shut out.
BOOST_AUTO_TEST_CASE(orphan_tx_equal_sources_keep_their_share)
{
    LOCK(cs_main);
    AddOrphans(MAX_ORPHAN_TRANSACTIONS / 2, TestSource(1));
    AddOrphans(MAX_ORPHAN_TRANSACTIONS / 2, TestSource(2));
    BOOST_REQUIRE_EQUAL(mapOrphanTransactions.size(), MAX_ORPHAN_TRANSACTIONS);

    std::vector<uint256> vB = AddOrphans(100, TestSource(2));
    BOOST_CHECK(mapOrphanTransactions.count(vB.back()));
    BOOST_CHECK_EQUAL(GetOrphanTxCount(TestSource(1)), MAX_ORPHAN_TRANSACTIONS / 2);
    BOOST_CHECK_EQUAL(GetOrphanTxCount(TestSource(2)), MAX_ORPHAN_TRANSACTIONS / 2);
}

// The pick within a source is uniform, whatever the other sources did: after
// a long run of another source's orphans, a new one is no likelier than any
// other of its source's to give way. Over 20 such probes a uniform pick loses
// about 0.04 of them (4 or more about 1 time in 10^7).
BOOST_AUTO_TEST_CASE(orphan_tx_pick_uniform)
{
    LOCK(cs_main);
    AddOrphans(MAX_ORPHAN_TRANSACTIONS / 2, TestSource(1));
    AddOrphans(MAX_ORPHAN_TRANSACTIONS / 2, TestSource(2));
    unsigned int nLost = 0;
    for (int nProbe = 0; nProbe < 20; nProbe++)
    {
        AddOrphans(5 * MAX_ORPHAN_TRANSACTIONS, TestSource(2));
        std::vector<uint256> vX = AddOrphans(1, TestSource(1));
        AddOrphans(1, TestSource(1));
        nLost += !mapOrphanTransactions.count(vX[0]);
    }
    BOOST_CHECK_LE(nLost, 3U);
}

// When every source holds one, a new source still finds room.
BOOST_AUTO_TEST_CASE(orphan_tx_many_sources_one_each)
{
    LOCK(cs_main);
    for (unsigned int n = 0; n < MAX_ORPHAN_TRANSACTIONS; n++)
        AddOrphans(1, TestSource(100 + n));
    BOOST_REQUIRE_EQUAL(mapOrphanTransactions.size(), MAX_ORPHAN_TRANSACTIONS);

    std::vector<uint256> vNew = AddOrphans(1, TestSource(1));
    BOOST_CHECK_EQUAL(CountHeld(vNew), 1U);
    BOOST_CHECK_EQUAL(mapOrphanTransactions.size(), MAX_ORPHAN_TRANSACTIONS);
}

// A held transaction goes once it is older than ORPHAN_TX_EXPIRE_TIME, at the
// next sweep.
BOOST_AUTO_TEST_CASE(orphan_tx_expires)
{
    LOCK(cs_main);
    int64_t nStart = GetTime() + 10 * ORPHAN_TX_EXPIRE_TIME;
    SetMockTime(nStart);
    std::vector<uint256> vOld = AddOrphans(3, TestSource(1));

    SetMockTime(nStart + ORPHAN_TX_EXPIRE_TIME - 1);
    std::vector<uint256> vYoung = AddOrphans(1, TestSource(2));
    BOOST_CHECK_EQUAL(CountHeld(vOld), 3U);

    SetMockTime(nStart + ORPHAN_TX_EXPIRE_TIME + ORPHAN_TX_EXPIRE_INTERVAL);
    std::vector<uint256> vNew = AddOrphans(1, TestSource(3));
    BOOST_CHECK_EQUAL(CountHeld(vOld), 0U);
    BOOST_CHECK_EQUAL(CountHeld(vYoung), 1U);
    BOOST_CHECK_EQUAL(CountHeld(vNew), 1U);
    BOOST_CHECK_EQUAL(mapOrphanTransactions.size(), 2U);
    BOOST_CHECK_EQUAL(mapOrphanTransactionsByPrev.size(), 2U);
}

// The sweep runs at most every ORPHAN_TX_EXPIRE_INTERVAL: a transaction past
// its time stays until the next sweep is due.
BOOST_AUTO_TEST_CASE(orphan_tx_sweep_interval)
{
    LOCK(cs_main);
    int64_t nStart = GetTime() + 10 * ORPHAN_TX_EXPIRE_TIME;
    SetMockTime(nStart);
    std::vector<uint256> vOld = AddOrphans(1, TestSource(1));

    SetMockTime(nStart + ORPHAN_TX_EXPIRE_TIME - 1); // a sweep; the next is due one interval on
    AddOrphans(1, TestSource(2));
    SetMockTime(nStart + ORPHAN_TX_EXPIRE_TIME + ORPHAN_TX_EXPIRE_INTERVAL / 2);
    AddOrphans(1, TestSource(2));
    BOOST_CHECK_EQUAL(CountHeld(vOld), 1U);

    SetMockTime(nStart + ORPHAN_TX_EXPIRE_TIME - 1 + ORPHAN_TX_EXPIRE_INTERVAL);
    AddOrphans(1, TestSource(2));
    BOOST_CHECK_EQUAL(CountHeld(vOld), 0U);
}

// After the clock steps back, the sweep runs, and a transaction whose time is
// further ahead than ORPHAN_TX_EXPIRE_TIME goes.
BOOST_AUTO_TEST_CASE(orphan_tx_clock_step_back)
{
    LOCK(cs_main);
    int64_t nStart = GetTime() + 10 * ORPHAN_TX_EXPIRE_TIME;
    SetMockTime(nStart);
    std::vector<uint256> vOld = AddOrphans(1, TestSource(1));

    SetMockTime(nStart - 10 * ORPHAN_TX_EXPIRE_TIME);
    std::vector<uint256> vNew = AddOrphans(1, TestSource(2));
    BOOST_CHECK_EQUAL(CountHeld(vOld), 0U);
    BOOST_CHECK_EQUAL(CountHeld(vNew), 1U);
}

// A transaction that leaves the store by another path (here the random trim)
// no longer counts for its source.
BOOST_AUTO_TEST_CASE(orphan_tx_erase_updates_source_count)
{
    LOCK(cs_main);
    std::vector<uint256> vA = AddOrphans(MAX_ORPHAN_TRANSACTIONS, TestSource(1));
    LimitOrphanTxSize(10);
    BOOST_REQUIRE_EQUAL(CountHeld(vA), 10U);
    BOOST_CHECK_EQUAL(GetOrphanTxCount(TestSource(1)), 10U);

    std::vector<uint256> vB = AddOrphans(MAX_ORPHAN_TRANSACTIONS - 10, TestSource(2));
    BOOST_REQUIRE_EQUAL(mapOrphanTransactions.size(), MAX_ORPHAN_TRANSACTIONS);

    std::vector<uint256> vC = AddOrphans(1, TestSource(3));
    BOOST_CHECK_EQUAL(CountHeld(vC), 1U);
    BOOST_CHECK_EQUAL(CountHeld(vA), 10U);
    BOOST_CHECK_EQUAL(CountHeld(vB), MAX_ORPHAN_TRANSACTIONS - 11);
}

// An orphan received from a peer is charged to the peer's network group; and
// a received transaction sweeps the store even when it is not held itself.
BOOST_AUTO_TEST_CASE(orphan_tx_from_peer)
{
    LOCK(cs_main);
    CNode node(INVALID_SOCKET, CAddress(CService("15.0.0.1", 9134)), "", true);
    node.nVersion = PROTOCOL_VERSION;
    node.SetRecvVersion(PROTOCOL_VERSION);
    node.fSuccessfullyConnected = true;

    int64_t nStart = GetTime() + 10 * ORPHAN_TX_EXPIRE_TIME;
    SetMockTime(nStart);
    CTransaction tx = TestOrphan();
    CDataStream ssTx(SER_NETWORK, PROTOCOL_VERSION);
    ssTx << tx;
    ReceiveAndProcess(node, "tx", ssTx);
    BOOST_CHECK(mapOrphanTransactions.count(tx.GetHash()));
    BOOST_CHECK_EQUAL(GetOrphanTxCount(node.addr.GetGroup()), 1U);

    // Past its time, a transaction the pool refuses outright (a nonstandard
    // output) still brings the sweep.
    SetMockTime(nStart + ORPHAN_TX_EXPIRE_TIME + ORPHAN_TX_EXPIRE_INTERVAL);
    CTransaction txRefused = TestOrphan();
    txRefused.vout[0].scriptPubKey = CScript() << OP_TRUE;
    CDataStream ssRefused(SER_NETWORK, PROTOCOL_VERSION);
    ssRefused << txRefused;
    ReceiveAndProcess(node, "tx", ssRefused);
    BOOST_CHECK(!mapOrphanTransactions.count(tx.GetHash()));
    BOOST_CHECK(!mapOrphanTransactions.count(txRefused.GetHash()));
}

BOOST_AUTO_TEST_SUITE_END()
