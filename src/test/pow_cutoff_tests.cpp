// Tests for the block the proof-of-work cutoff is checked against.
#include <boost/test/unit_test.hpp>

#include "main.h"

BOOST_AUTO_TEST_SUITE(pow_cutoff_tests)

// The parent when it is known.
BOOST_AUTO_TEST_CASE(cutoff_index_parent_or_best)
{
    LOCK(cs_main);
    BOOST_REQUIRE(nBestHeight <= LAST_POW_BLOCK_HEIGHT);

    struct Restore
    {
        CBlockIndex* pindexBestSaved;
        uint256 hashParent;
        Restore() : pindexBestSaved(pindexBest) {}
        ~Restore()
        {
            pindexBest = pindexBestSaved;
            mapBlockIndex.erase(hashParent);
        }
    } restore;

    CBlockIndex parent, best;
    restore.hashParent = uint256(0xc0ffee);
    parent.phashBlock = &mapBlockIndex.insert(std::make_pair(restore.hashParent, &parent)).first->first;
    pindexBest = &best;

    BOOST_CHECK(GetPoWCutoffIndex(restore.hashParent) == &parent);
    BOOST_CHECK(GetPoWCutoffIndex(uint256(0xabcdef)) == &best);
    BOOST_CHECK(GetPoWCutoffIndex(pindexGenesisBlock->GetBlockHash()) == pindexGenesisBlock);
}

// A proof-of-work block is refused when its parent is stamped after the
// cutoff time.
BOOST_AUTO_TEST_CASE(pow_block_past_cutoff)
{
    LOCK(cs_main);
    BOOST_REQUIRE(!mapBlockIndex.count(hashLastPoWBlock));

    struct Restore
    {
        CBlockIndex* pindexBestSaved;
        uint256 hashParent;
        Restore() : pindexBestSaved(pindexBest) {}
        ~Restore()
        {
            pindexBest = pindexBestSaved;
            mapBlockIndex.erase(hashParent);
        }
    } restore;

    CBlockIndex parent;
    parent.nTime = nTimeV231 - 1;
    restore.hashParent = uint256(0xbeef);
    parent.phashBlock = &mapBlockIndex.insert(std::make_pair(restore.hashParent, &parent)).first->first;
    pindexBest = &parent;

    CBlock pow;
    CTransaction coinbase;
    coinbase.vin.resize(1);
    coinbase.vin[0].prevout.SetNull();
    coinbase.vout.resize(1);
    pow.vtx.push_back(coinbase);
    BOOST_REQUIRE(pow.IsProofOfWork());

    // A parent stamped before the cutoff
    pow.hashPrevBlock = restore.hashParent;
    BOOST_CHECK(!IsPoWBlockPastCutoff(pow));
    // A parent stamped at the cutoff time, and one after it
    parent.nTime = nTimeV231;
    BOOST_CHECK(!IsPoWBlockPastCutoff(pow));
    parent.nTime = nTimeV231 + 1;
    BOOST_CHECK(IsPoWBlockPastCutoff(pow));

    // A proof-of-stake block is never refused by this check
    CBlock pos = pow;
    CTransaction coinstake;
    coinstake.vin.resize(1);
    coinstake.vin[0].prevout = COutPoint(uint256(7), 0);
    coinstake.vout.resize(2);
    coinstake.vout[0].SetEmpty();
    coinstake.vout[1].nValue = 1;
    pos.vtx.push_back(coinstake);
    BOOST_REQUIRE(pos.IsProofOfStake());
    BOOST_CHECK(!IsPoWBlockPastCutoff(pos));
}

// A node whose main chain holds the last proof-of-work block refuses every
// proof-of-work block.
BOOST_AUTO_TEST_CASE(pow_cutoff_past_last_pow_block)
{
    LOCK(cs_main);
    BOOST_REQUIRE(!mapBlockIndex.count(hashLastPoWBlock));

    struct Restore
    {
        CBlockIndex* pindexBestSaved;
        int nBestHeightSaved;
        uint256 hashParent;
        Restore() : pindexBestSaved(pindexBest), nBestHeightSaved(nBestHeight) {}
        ~Restore()
        {
            pindexBest = pindexBestSaved;
            nBestHeight = nBestHeightSaved;
            mapBlockIndex.erase(hashParent);
            mapBlockIndex.erase(hashLastPoWBlock);
        }
    } restore;

    BOOST_CHECK_EQUAL(LAST_POW_BLOCK_HEIGHT, 954987);
    BOOST_CHECK_EQUAL(hashLastPoWBlock.GetHex(), "0000000000025879689044d77660eae84f5e0cedda0af152c2e85e36f640df56");

    CBlockIndex parent, last;
    parent.nTime = nTimeV231 - 1;
    parent.nHeight = LAST_POW_BLOCK_HEIGHT - 10;
    restore.hashParent = uint256(0x51);
    parent.phashBlock = &mapBlockIndex.insert(std::make_pair(restore.hashParent, &parent)).first->first;

    CBlock pow;
    CTransaction coinbase;
    coinbase.vin.resize(1);
    coinbase.vin[0].prevout.SetNull();
    coinbase.vout.resize(1);
    pow.vtx.push_back(coinbase);
    pow.hashPrevBlock = restore.hashParent;

    // Before the last proof-of-work block: the parent decides
    pindexBest = &parent;
    nBestHeight = parent.nHeight;
    BOOST_CHECK(!IsPoWBlockPastCutoff(pow));

    // The last proof-of-work block is the best block: every one is refused
    last.nHeight = LAST_POW_BLOCK_HEIGHT;
    last.phashBlock = &mapBlockIndex.insert(std::make_pair(hashLastPoWBlock, &last)).first->first;
    pindexBest = &last;
    nBestHeight = LAST_POW_BLOCK_HEIGHT;
    BOOST_CHECK(IsPoWBlockPastCutoff(pow));

    // And once it is deeper in the main chain
    CBlockIndex next;
    next.nHeight = LAST_POW_BLOCK_HEIGHT + 1;
    next.pprev = &last;
    last.pnext = &next;
    pindexBest = &next;
    nBestHeight = next.nHeight;
    BOOST_CHECK(IsPoWBlockPastCutoff(pow));
}

// An orphan connects once its parent is known: the proof-of-work cutoff is
// checked against that parent before the block is accepted.
BOOST_AUTO_TEST_CASE(pow_cutoff_orphan_connect)
{
    LOCK(cs_main);

    struct Restore
    {
        CBlockIndex* pindexBestSaved;
        uint256 hashParent;
        Restore() : pindexBestSaved(pindexBest) {}
        ~Restore()
        {
            pindexBest = pindexBestSaved;
            mapBlockIndex.erase(hashParent);
        }
    } restore;

    CBlockIndex parent;
    parent.nTime = nTimeV231 + 1;
    restore.hashParent = uint256(0x61);
    parent.phashBlock = &mapBlockIndex.insert(std::make_pair(restore.hashParent, &parent)).first->first;
    pindexBest = &parent;

    CBlock pow;
    CTransaction coinbase;
    coinbase.vin.resize(1);
    coinbase.vin[0].prevout.SetNull();
    coinbase.vout.resize(1);
    pow.vtx.push_back(coinbase);
    pow.hashPrevBlock = restore.hashParent;

    // Refused on the cutoff, unscored
    BOOST_CHECK(!AcceptOrphanBlock(&pow));
    BOOST_CHECK_EQUAL(pow.nDoS, 0);
}

// A known parent at or above the last proof-of-work block's height: refused
// whatever its time.
BOOST_AUTO_TEST_CASE(pow_cutoff_parent_height)
{
    LOCK(cs_main);
    BOOST_REQUIRE(nBestHeight <= LAST_POW_BLOCK_HEIGHT);

    struct Restore
    {
        uint256 hashParent;
        ~Restore() { mapBlockIndex.erase(hashParent); }
    } restore;

    CBlockIndex parent;
    parent.nTime = nTimeV231 - 1;
    parent.nHeight = LAST_POW_BLOCK_HEIGHT - 1;
    restore.hashParent = uint256(0x71);
    parent.phashBlock = &mapBlockIndex.insert(std::make_pair(restore.hashParent, &parent)).first->first;

    CBlock pow;
    CTransaction coinbase;
    coinbase.vin.resize(1);
    coinbase.vin[0].prevout.SetNull();
    coinbase.vout.resize(1);
    pow.vtx.push_back(coinbase);
    pow.hashPrevBlock = restore.hashParent;

    BOOST_CHECK(!IsPoWBlockPastCutoff(pow));
    parent.nHeight = LAST_POW_BLOCK_HEIGHT;
    BOOST_CHECK(IsPoWBlockPastCutoff(pow));
}

// ProcessBlock refuses a proof-of-work block once the last proof-of-work block
// is in the main chain, before its other checks, without a score.
BOOST_AUTO_TEST_CASE(pow_cutoff_in_process_block)
{
    LOCK(cs_main);

    BOOST_REQUIRE(!mapBlockIndex.count(hashLastPoWBlock));

    struct Restore
    {
        CBlockIndex* pindexBestSaved;
        int nBestHeightSaved;
        uint256 hashParent;
        Restore() : pindexBestSaved(pindexBest), nBestHeightSaved(nBestHeight) {}
        ~Restore()
        {
            pindexBest = pindexBestSaved;
            nBestHeight = nBestHeightSaved;
            mapBlockIndex.erase(hashParent);
            mapBlockIndex.erase(hashLastPoWBlock);
        }
    } restore;

    CBlockIndex parent;
    parent.nTime = nTimeV231 - 1;
    restore.hashParent = uint256(0x81);
    parent.phashBlock = &mapBlockIndex.insert(std::make_pair(restore.hashParent, &parent)).first->first;

    CBlock pow;
    CTransaction coinbase;
    coinbase.vin.resize(1);
    coinbase.vin[0].prevout.SetNull();
    coinbase.vout.resize(1);
    pow.vtx.push_back(coinbase);
    pow.hashPrevBlock = restore.hashParent;
    BOOST_REQUIRE(pow.IsProofOfWork());

    // The last proof-of-work block is the best block: refused unscored,
    // before CheckBlock
    CBlockIndex last;
    last.nHeight = LAST_POW_BLOCK_HEIGHT;
    last.phashBlock = &mapBlockIndex.insert(std::make_pair(hashLastPoWBlock, &last)).first->first;
    pindexBest = &last;
    nBestHeight = LAST_POW_BLOCK_HEIGHT;
    BOOST_CHECK(!ProcessBlock(NULL, &pow));
    BOOST_CHECK_EQUAL(pow.nDoS, 0);

    // Before it, the same block goes on to CheckBlock, which scores it
    mapBlockIndex.erase(hashLastPoWBlock);
    pindexBest = restore.pindexBestSaved;
    nBestHeight = restore.nBestHeightSaved;
    CBlock pow2 = pow;
    BOOST_CHECK(!ProcessBlock(NULL, &pow2));
    BOOST_CHECK(pow2.nDoS > 0);
}

BOOST_AUTO_TEST_SUITE_END()
