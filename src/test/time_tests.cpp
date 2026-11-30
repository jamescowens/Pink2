// Tests for how the node uses its clock and the clocks of others.
#include <boost/test/unit_test.hpp>

#include <string>

#include "main.h"
#include "net.h"
#include "ntp.h"
#include "txdb.h"
#include "util.h"

namespace {

void ReceiveAndProcess(CNode& node, const char* pszCommand, const CDataStream& ssPayload)
{
    CDataStream ssMsg(SER_NETWORK, INIT_PROTO_VERSION);
    CMessageHeader hdr(pszCommand, ssPayload.size());
    uint256 hash = Hash(ssPayload.begin(), ssPayload.end());
    memcpy(&hdr.nChecksum, &hash, sizeof(hdr.nChecksum));
    ssMsg << hdr;
    ssMsg.write(&ssPayload[0], ssPayload.size());
    std::string strMsg = ssMsg.str();
    BOOST_REQUIRE(node.ReceiveMsgBytes(strMsg.data(), strMsg.size()));
    ProcessMessages(&node);
}

CDataStream VersionPayload(int64_t nTime, const std::string& strSubVer)
{
    CDataStream ss(SER_NETWORK, INIT_PROTO_VERSION);
    CAddress addrMe(CService("10.0.0.2", 9134));
    CAddress addrFrom(CService("10.0.0.1", 9134));
    uint64_t nNonce = 54321;
    int nStartingHeight = 0;
    ss << PROTOCOL_VERSION << (uint64_t)NODE_NETWORK << nTime << addrMe << addrFrom << nNonce << strSubVer << nStartingHeight;
    return ss;
}

CTransaction TxAt(int64_t nTime)
{
    CTransaction tx;
    tx.nTime = nTime;
    tx.vin.resize(1);
    tx.vin[0].prevout = COutPoint(GetRandHash(), 0);
    tx.vout.resize(1);
    tx.vout[0].nValue = COIN;
    tx.vout[0].scriptPubKey = CScript() << OP_DUP << OP_HASH160 << std::vector<unsigned char>(20, 7) << OP_EQUALVERIFY << OP_CHECKSIG;
    return tx;
}

// Ticks of one second until a refresh is due, with a clock step on the first.
int TicksUntilDue(CNTPRefreshSchedule& schedule, bool fStepFirst, int nMaxTicks)
{
    for (int i = 1; i <= nMaxTicks; i++)
    {
        schedule.Tick(fStepFirst && i == 1);
        if (schedule.Due())
            return i;
    }
    return -1;
}

struct NTPSuccessSaved
{
    bool fSaved;
    NTPSuccessSaved() : fSaved(fNTPSuccess) {}
    ~NTPSuccessSaved() { fNTPSuccess = fSaved; }
};

} // namespace

BOOST_AUTO_TEST_SUITE(time_tests)

BOOST_AUTO_TEST_CASE(version_from_peer_with_other_clock_is_processed)
{
    NTPSuccessSaved saved;
    fNTPSuccess = true;

    CNode nodeAhead(INVALID_SOCKET, CAddress(CService("10.0.1.1", 9134)), "", true);
    ReceiveAndProcess(nodeAhead, "version", VersionPayload(GetAdjustedTime() + 20, "/ahead/"));
    BOOST_CHECK_EQUAL(nodeAhead.strSubVer, "/ahead/");

    CNode nodeBehind(INVALID_SOCKET, CAddress(CService("10.0.1.2", 9134)), "", true);
    ReceiveAndProcess(nodeBehind, "version", VersionPayload(GetAdjustedTime() - 10 * 60, "/behind/"));
    BOOST_CHECK_EQUAL(nodeBehind.strSubVer, "/behind/");
}

BOOST_AUTO_TEST_CASE(transaction_ahead_of_clock_refused_without_score)
{
    LOCK(cs_main);
    CTxDB txdb("r");

    // Within the bound: past the clock check, it stops at its unknown input.
    CTransaction txSoon = TxAt(GetAdjustedTime() + 9 * 60);
    bool fMissingInputs = false;
    BOOST_CHECK(!mempool.accept(txdb, txSoon, &fMissingInputs));
    BOOST_CHECK(fMissingInputs);

    // Beyond it: refused by the pool, with no score. The transaction's own
    // checks do not depend on the clock.
    CTransaction txLate = TxAt(GetAdjustedTime() + 11 * 60);
    BOOST_CHECK(txLate.CheckTransaction());
    fMissingInputs = false;
    BOOST_CHECK(!mempool.accept(txdb, txLate, &fMissingInputs));
    BOOST_CHECK(!fMissingInputs);
    BOOST_CHECK_EQUAL(txLate.nDoS, 0);
}

BOOST_AUTO_TEST_CASE(ntp_offset_is_median_of_samples)
{
    int64_t nOffset = 12345;
    std::vector<int64_t> v;
    BOOST_CHECK(!NTPOffsetFromSamples(v, nOffset));

    // Four samples, one far from the others: the median.
    v.push_back(2100000);
    v.push_back(2300000);
    v.push_back(1900000);
    v.push_back(3600 * 1000000LL);
    BOOST_REQUIRE(NTPOffsetFromSamples(v, nOffset));
    BOOST_CHECK_EQUAL(nOffset, 2);

    // A clock ahead of the servers.
    v.clear();
    v.push_back(-4700000);
    v.push_back(-5200000);
    v.push_back(-5100000);
    BOOST_REQUIRE(NTPOffsetFromSamples(v, nOffset));
    BOOST_CHECK_EQUAL(nOffset, -5);
}

BOOST_AUTO_TEST_CASE(ntp_offset_of_identical_samples)
{
    int64_t nOffset = 0;
    std::vector<int64_t> v(4, 3 * 1000000LL);
    BOOST_REQUIRE(NTPOffsetFromSamples(v, nOffset));
    BOOST_CHECK_EQUAL(nOffset, 3);
    v.assign(3, -2 * 1000000LL);
    BOOST_REQUIRE(NTPOffsetFromSamples(v, nOffset));
    BOOST_CHECK_EQUAL(nOffset, -2);
}

static std::vector<unsigned char> NTPReply(uint8_t nLeapVersionMode, uint8_t nStratum, uint32_t nSeconds, uint32_t nFraction)
{
    std::vector<unsigned char> v(48, 0);
    v[0] = nLeapVersionMode;
    v[1] = nStratum;
    uint32_t nSecondsBE = htonl(nSeconds), nFractionBE = htonl(nFraction);
    memcpy(&v[40], &nSecondsBE, 4);
    memcpy(&v[44], &nFractionBE, 4);
    return v;
}

BOOST_AUTO_TEST_CASE(ntp_reply_parsed)
{
    const uint32_t nUnixEpochInNTP = 2208988800u;
    int64_t nMicros = 0;

    // 2023-11-14 22:13:20 UTC and a half second, from a stratum 2 server.
    std::vector<unsigned char> v = NTPReply(0x24, 2, nUnixEpochInNTP + 1700000000u, 0x80000000u);
    BOOST_REQUIRE(ParseNTPReply(&v[0], 48, nMicros));
    BOOST_CHECK_EQUAL(nMicros, 1700000000LL * 1000000 + 500000);

    // After the NTP era rolls over in 2036.
    v = NTPReply(0x24, 2, 100u, 0);
    BOOST_REQUIRE(ParseNTPReply(&v[0], 48, nMicros));
    BOOST_CHECK_EQUAL(nMicros, ((1LL << 32) + 100 - nUnixEpochInNTP) * 1000000);

    BOOST_CHECK(!ParseNTPReply(&v[0], 47, nMicros));                 // short
    v = NTPReply(0xe4, 2, nUnixEpochInNTP + 1700000000u, 0);
    BOOST_CHECK(!ParseNTPReply(&v[0], 48, nMicros));                 // not synchronized
    v = NTPReply(0x24, 0, nUnixEpochInNTP + 1700000000u, 0);
    BOOST_CHECK(!ParseNTPReply(&v[0], 48, nMicros));                 // kiss-o'-death
    v = NTPReply(0x24, 2, 0xffffffffu, 0);
    BOOST_CHECK(!ParseNTPReply(&v[0], 48, nMicros));                 // no time to give
}

BOOST_AUTO_TEST_CASE(ntp_clock_step_seen_against_steady_clock)
{
    BOOST_CHECK(!NTPClockStepped(1000000, 1000000));
    BOOST_CHECK(!NTPClockStepped(5000000, 4900000));
    // The system clock set forward or back.
    BOOST_CHECK(NTPClockStepped(120 * 1000000LL, 1000000));
    BOOST_CHECK(NTPClockStepped(-300 * 1000000LL, 1000000));
}

BOOST_AUTO_TEST_CASE(ntp_refresh_hourly_and_after_clock_step)
{
    // Every hour.
    CNTPRefreshSchedule s1;
    BOOST_CHECK_EQUAL(TicksUntilDue(s1, false, 4000), NTP_REFRESH_INTERVAL);
    s1.Done(true);
    BOOST_CHECK_EQUAL(TicksUntilDue(s1, false, 4000), NTP_REFRESH_INTERVAL);

    // A step late in the hour: at once.
    CNTPRefreshSchedule s2;
    for (int i = 0; i < NTP_REFRESH_INTERVAL - 300; i++)
        s2.Tick(false);
    BOOST_CHECK_EQUAL(TicksUntilDue(s2, true, 4000), 1);

    // A step just after a refresh: once NTP_MIN_REFRESH_GAP has passed.
    CNTPRefreshSchedule s3;
    for (int i = 0; i < 10; i++)
        s3.Tick(false);
    BOOST_CHECK_EQUAL(TicksUntilDue(s3, true, 4000), NTP_MIN_REFRESH_GAP - 10);

    // That refresh fails: once more a minute later, then hourly again.
    s3.Done(false);
    BOOST_CHECK_EQUAL(TicksUntilDue(s3, false, 4000), NTP_MIN_REFRESH_GAP);
    s3.Done(false);
    BOOST_CHECK_EQUAL(TicksUntilDue(s3, false, 4000), NTP_REFRESH_INTERVAL);

    // A step on every tick: the refresh is due after NTP_MIN_REFRESH_GAP.
    CNTPRefreshSchedule s4;
    int i = 1;
    for (; i <= 4000; i++)
    {
        s4.Tick(true);
        if (s4.Due())
            break;
    }
    BOOST_CHECK_EQUAL(i, NTP_MIN_REFRESH_GAP);
}

// Moving the transaction time check to the pool leaves block verdicts as
// they were: the block's time bounds its transactions.
BOOST_AUTO_TEST_CASE(block_with_transaction_after_its_time_refused)
{
    int64_t nNow = GetAdjustedTime();
    CBlock block;
    block.nVersion = CBlock::CURRENT_VERSION;
    block.hashPrevBlock = GetRandHash();
    block.nTime = nNow;
    block.nBits = 0x1f3fffff;
    CTransaction txCoinBase;
    txCoinBase.nTime = nNow;
    txCoinBase.vin.resize(1);
    txCoinBase.vin[0].prevout.SetNull();
    txCoinBase.vin[0].scriptSig = CScript() << 1 << 2;
    txCoinBase.vout.resize(1);
    txCoinBase.vout[0].nValue = COIN;
    txCoinBase.vout[0].scriptPubKey = CScript() << OP_TRUE;
    block.vtx.push_back(txCoinBase);

    block.vtx.push_back(TxAt(nNow - 10));
    block.hashMerkleRoot = block.BuildMerkleTree();
    BOOST_CHECK(block.CheckBlock(false, true, false));

    block.vtx[1] = TxAt(nNow + 11 * 60);
    block.hashMerkleRoot = block.BuildMerkleTree();
    BOOST_CHECK(!block.CheckBlock(false, true, false));
}

BOOST_AUTO_TEST_SUITE_END()
