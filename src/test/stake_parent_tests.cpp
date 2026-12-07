// Tests for the stake rules taken from a block's parent: the stake spacing in
// the retarget, the stake reward and the Flash weight cap.
#include <boost/test/unit_test.hpp>

#include "bignum.h"
#include "kernel.h"
#include "main.h"

namespace {

// Puts pindexBest back when a test ends
struct BestRestore
{
    CBlockIndex* pindexBestSaved;
    BestRestore() : pindexBestSaved(pindexBest) {}
    ~BestRestore() { pindexBest = pindexBestSaved; }
};

// Three proof-of-stake blocks 120 s apart with the same nBits, the last at
// nHeightLast and stamped nTimeLast
struct StakeChain
{
    CBlockIndex a, b, c;
    StakeChain(int nHeightLast, unsigned int nTimeLast, unsigned int nBits)
    {
        a.nHeight = nHeightLast - 2;
        b.nHeight = nHeightLast - 1;
        c.nHeight = nHeightLast;
        a.nTime = nTimeLast - 240;
        b.nTime = nTimeLast - 120;
        c.nTime = nTimeLast;
        b.pprev = &a;
        c.pprev = &b;
        a.nBits = b.nBits = c.nBits = nBits;
        a.SetProofOfStake();
        b.SetProofOfStake();
        c.SetProofOfStake();
    }
};

const unsigned int STAKE_BITS = 0x1c0fffff;

// The next target after a spacing of 120 s, for a stake spacing of 360 s
unsigned int BitsAt360(unsigned int nBits)
{
    CBigNum bn;
    bn.SetCompact(nBits);
    bn *= (19 * 360 + 240);
    bn /= (21 * 360);
    return bn.GetCompact();
}

// The kernel target of a 200,000 PINK coin, 20 days old, staked at nTimeTx
// on a block built on pindexPrev
uint256 KernelTarget(const CBlockIndex* pindexPrev, unsigned int nTimeTx)
{
    CTransaction txPrev;
    txPrev.nTime = nTimeTx - 20 * 86400;
    txPrev.vout.resize(1);
    txPrev.vout[0].nValue = 200000 * COIN;
    const COutPoint prevout(txPrev.GetHash(), 0);

    // The target is set before the stake modifier is looked up, so it is
    // read even though uint256(1) is not an indexed block and the check
    // returns false
    uint256 hashProof, target;
    CheckStakeKernelHash(pindexPrev, 0x1d0ca3e8, uint256(1), txPrev.nTime, 0, txPrev, prevout, nTimeTx, hashProof, target);
    return target;
}

} // namespace

BOOST_AUTO_TEST_SUITE(stake_parent_tests)

// The rules apply to a block whose parent is stamped after nTimeV231.
BOOST_AUTO_TEST_CASE(pow_disabled_for_child_of_parent_time)
{
    CBlockIndex parent;
    parent.nTime = nTimeV231;
    BOOST_CHECK(!IsPoWDisabledForChildOf(&parent));
    parent.nTime = nTimeV231 + 1;
    BOOST_CHECK(IsPoWDisabledForChildOf(&parent));
    BOOST_CHECK(!IsPoWDisabledForChildOf(NULL));
}

// The non-Flash stake spacing is 360 s for a block whose parent is stamped
// before nTimeV231 and 120 s after it.
BOOST_AUTO_TEST_CASE(stake_spacing_by_parent_time)
{
    LOCK(cs_main);
    BestRestore restore;

    // Before: 23:50 UTC, in both retarget versions (820,000 takes the second,
    // 800,000 the first). After: 00:10 UTC. No block here is in a Flash hour.
    const int vHeightsBefore[] = {820000, 800000};
    for (int nHeight : vHeightsBefore)
    {
        StakeChain before(nHeight, nTimeV231 - 600, STAKE_BITS);
        BOOST_REQUIRE(!IsFlashStake(before.a.nTime) && !IsFlashStake(before.c.nTime + 120));
        pindexBest = &before.c;
        BOOST_CHECK_EQUAL(GetNextTargetRequired(&before.c, true, before.c.nTime + 120), BitsAt360(STAKE_BITS));
    }

    StakeChain after(1000000, nTimeV231 + 600, STAKE_BITS);
    BOOST_REQUIRE(!IsFlashStake(after.a.nTime) && !IsFlashStake(after.c.nTime + 120));
    pindexBest = &after.c;
    BOOST_CHECK_EQUAL(GetNextTargetRequired(&after.c, true, after.c.nTime + 120), STAKE_BITS);
}

// The non-Flash stake reward is split by three for a block whose parent is
// stamped after nTimeV231. The Flash reward is not.
BOOST_AUTO_TEST_CASE(stake_reward_split_by_parent_time)
{
    LOCK(cs_main);
    BestRestore restore;

    // Before: 19:50 UTC, staked at 19:52 (normal) and 20:12 (Flash)
    StakeChain before(820000, nTimeV231 - 4 * 3600 - 600, STAKE_BITS);
    const unsigned int nTimeNormalBefore = before.c.nTime + 120;
    const unsigned int nTimeFlashBefore = before.c.nTime + 1320;
    BOOST_REQUIRE(!IsFlashStake(nTimeNormalBefore) && IsFlashStake(nTimeFlashBefore));
    pindexBest = &before.c;
    BOOST_CHECK_EQUAL(GetProofOfStakeReward(&before.c, 0, 0, 820001, nTimeNormalBefore), 100 * COIN);
    BOOST_CHECK_EQUAL(GetProofOfStakeReward(&before.c, 0, 0, 820001, nTimeFlashBefore), 150 * COIN);

    // After: 00:10 UTC, staked at 00:12 (normal) and 01:12 (Flash). One
    // halving at 1,000,001.
    StakeChain after(1000000, nTimeV231 + 600, STAKE_BITS);
    const unsigned int nTimeNormalAfter = after.c.nTime + 120;
    const unsigned int nTimeFlashAfter = after.c.nTime + 3720;
    BOOST_REQUIRE(!IsFlashStake(nTimeNormalAfter) && IsFlashStake(nTimeFlashAfter));
    pindexBest = &after.c;
    BOOST_CHECK_EQUAL(GetProofOfStakeReward(&after.c, 0, 0, 1000001, nTimeNormalAfter), (100 * COIN >> 1) / 3);
    BOOST_CHECK_EQUAL(GetProofOfStakeReward(&after.c, 0, 0, 1000001, nTimeFlashAfter), 150 * COIN >> 1);
    // Fees are added to the subsidy
    BOOST_CHECK_EQUAL(GetProofOfStakeReward(&after.c, 0, 7, 1000001, nTimeNormalAfter), (100 * COIN >> 1) / 3 + 7);
}

// A Flash stake's weight is capped at 7 days for a block whose parent is
// stamped after nTimeV231, and at 30 days before it.
BOOST_AUTO_TEST_CASE(flash_weight_cap_by_parent_time)
{
    LOCK(cs_main);
    BestRestore restore;

    // Before: parent at 00:59 UTC on Aug 8, 2019, staked at 01:00
    CBlockIndex before;
    const unsigned int nTimeTxBefore = nTimeV231 - 86400 + 3600;
    before.nTime = nTimeTxBefore - 60;
    BOOST_REQUIRE(IsFlashStake(nTimeTxBefore));
    pindexBest = &before;
    const uint256 target30 = KernelTarget(&before, nTimeTxBefore);

    // After: staked at 01:00 UTC on a later day
    CBlockIndex after;
    const unsigned int nTimeTxAfter = 86400 * 20500 + 1 * 3600;
    after.nTime = nTimeV231 + 1;
    BOOST_REQUIRE(IsFlashStake(nTimeTxAfter));
    pindexBest = &after;
    const uint256 target7 = KernelTarget(&after, nTimeTxAfter);

    // weight in coin-days: 200,000 x (20 d - 1 h) against 200,000 x 7 d
    CBigNum bnTarget;
    bnTarget.SetCompact(0x1d0ca3e8);
    BOOST_CHECK(target30 == (CBigNum((int64_t)200000 * (20 * 86400 - 3600) / 86400) * bnTarget).getuint256());
    BOOST_CHECK(target7 == (CBigNum(200000 * 7) * bnTarget).getuint256());
}

BOOST_AUTO_TEST_SUITE_END()
