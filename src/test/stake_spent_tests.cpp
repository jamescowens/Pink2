// Tests for refusing a stake whose coin is spent in the block's own ancestry.
#include <boost/test/unit_test.hpp>
#include <boost/foreach.hpp>

#include "main.h"

namespace {

// Block indexes that are not in mapBlockIndex, linked by pprev.
struct TestChain
{
    CBlockIndex* pindexBestSaved;
    std::vector<CBlockIndex*> vIndex;
    std::vector<uint256*> vHash;
    TestChain() : pindexBestSaved(pindexBest) {}
    CBlockIndex* Add(CBlockIndex* pprev)
    {
        CBlockIndex* pindex = new CBlockIndex();
        uint256* phash = new uint256(GetRandHash());
        pindex->phashBlock = phash;
        pindex->pprev = pprev;
        pindex->nHeight = pprev ? pprev->nHeight + 1 : 0;
        vIndex.push_back(pindex);
        vHash.push_back(phash);
        return pindex;
    }
    // Makes the branch ending at pindex the main chain, pindex its tip.
    void MakeMain(CBlockIndex* pindex)
    {
        BOOST_FOREACH(CBlockIndex* p, vIndex)
            p->pnext = NULL;
        for (CBlockIndex* p = pindex; p->pprev; p = p->pprev)
            p->pprev->pnext = p;
        pindexBest = pindex;
    }
    ~TestChain()
    {
        pindexBest = pindexBestSaved;
        BOOST_FOREACH(CBlockIndex* p, vIndex)
            delete p;
        BOOST_FOREACH(uint256* p, vHash)
            delete p;
    }
};

// Removes a test block from mapBlockIndex on scope exit, including a failed REQUIRE.
struct IndexedBlock
{
    uint256 hash;
    CBlockIndex* pindex;
    IndexedBlock() : pindex(NULL) {}
    ~IndexedBlock()
    {
        if (pindex)
        {
            mapBlockIndex.erase(hash);
            delete pindex;
        }
    }
};

} // namespace

BOOST_AUTO_TEST_SUITE(stake_spent_tests)

// The spend counts when it is in the main chain at or below the block's fork
// point: the newest main-chain block among its ancestors.
BOOST_AUTO_TEST_CASE(spend_counts_at_or_below_the_fork_point)
{
    TestChain chain;
    // Main chain 0..10, and a side branch s7, s8 on main block 6.
    std::vector<CBlockIndex*> vMain;
    vMain.push_back(chain.Add(NULL));
    for (int i = 1; i <= 10; i++)
        vMain.push_back(chain.Add(vMain.back()));
    CBlockIndex* s7 = chain.Add(vMain[6]);
    CBlockIndex* s8 = chain.Add(s7);
    chain.MakeMain(vMain[10]);

    // An unspent coin.
    BOOST_CHECK(!IsSpentInAncestry(vMain[10], NULL));
    BOOST_CHECK(!IsSpentInAncestry(s8, NULL));

    // A block on the tip: its fork point is the tip.
    BOOST_CHECK(IsSpentInAncestry(vMain[10], vMain[10]));
    BOOST_CHECK(IsSpentInAncestry(vMain[10], vMain[1]));

    // A block on main block 8, below the tip: its fork point is block 8.
    BOOST_CHECK(IsSpentInAncestry(vMain[8], vMain[8]));
    BOOST_CHECK(!IsSpentInAncestry(vMain[8], vMain[9]));

    // A block on the side branch: its fork point is main block 6.
    BOOST_CHECK(IsSpentInAncestry(s8, vMain[6]));
    BOOST_CHECK(IsSpentInAncestry(s8, vMain[0]));
    BOOST_CHECK(IsSpentInAncestry(s7, vMain[6]));
    BOOST_CHECK(!IsSpentInAncestry(s8, vMain[7]));
    BOOST_CHECK(!IsSpentInAncestry(s8, vMain[10]));

    // A spend outside the main chain counts for nothing.
    BOOST_CHECK(!IsSpentInAncestry(s8, s7));
    BOOST_CHECK(!IsSpentInAncestry(vMain[10], s7));

    // After a reorganization to s8, the old main blocks 7..10 are the side branch.
    chain.MakeMain(s8);
    BOOST_CHECK(IsSpentInAncestry(vMain[10], vMain[6]));
    BOOST_CHECK(!IsSpentInAncestry(vMain[10], s7));
    BOOST_CHECK(!IsSpentInAncestry(vMain[10], vMain[7]));
    BOOST_CHECK(IsSpentInAncestry(s8, s7));
    BOOST_CHECK(IsSpentInAncestry(s8, s8));
}

// The spending block is found by reading its header from the block file and
// looking its hash up in mapBlockIndex.
BOOST_AUTO_TEST_CASE(spending_block_is_read_from_the_block_file)
{
    LOCK(cs_main);

    CBlock block;
    block.nVersion = CBlock::CURRENT_VERSION;
    block.hashPrevBlock = pindexGenesisBlock->GetBlockHash();
    block.nTime = pindexGenesisBlock->nTime + 600;
    block.nBits = pindexGenesisBlock->nBits;
    CTransaction tx;
    tx.nTime = block.nTime;
    tx.vin.resize(1);
    tx.vin[0].prevout.SetNull();
    tx.vin[0].scriptSig = CScript() << (int64_t)1 << OP_0;
    tx.vout.resize(1);
    tx.vout[0].scriptPubKey = CScript() << OP_TRUE;
    block.vtx.push_back(tx);
    block.hashMerkleRoot = block.BuildMerkleTree();

    unsigned int nFile = 0, nBlockPos = 0;
    BOOST_REQUIRE(block.WriteToDisk(nFile, nBlockPos));

    IndexedBlock indexed;
    indexed.hash = block.GetHash();
    BOOST_REQUIRE(!mapBlockIndex.count(indexed.hash));
    indexed.pindex = new CBlockIndex(nFile, nBlockPos, block);
    indexed.pindex->phashBlock = &mapBlockIndex.insert(std::make_pair(indexed.hash, indexed.pindex)).first->first;

    // Output 2 is spent by a transaction in the block; 0 and 1 are unspent.
    CTxIndex txindex(CDiskTxPos(0, 0, 0), 3);
    txindex.vSpent[2] = CDiskTxPos(nFile, nBlockPos, nBlockPos + 81);

    BOOST_CHECK(GetSpendingBlock(txindex, 2) == indexed.pindex);
    BOOST_CHECK(GetSpendingBlock(txindex, 0) == NULL);
    BOOST_CHECK(GetSpendingBlock(txindex, 3) == NULL);

    // A position that cannot be read.
    txindex.vSpent[1] = CDiskTxPos(nFile + 1000, 0, 0);
    BOOST_CHECK(GetSpendingBlock(txindex, 1) == NULL);

    // A block that is not indexed.
    mapBlockIndex.erase(indexed.hash);
    BOOST_CHECK(GetSpendingBlock(txindex, 2) == NULL);
    mapBlockIndex.insert(std::make_pair(indexed.hash, indexed.pindex));
}

BOOST_AUTO_TEST_SUITE_END()
