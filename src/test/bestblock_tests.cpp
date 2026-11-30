// Tests that SetBestChain takes the last block it connected as the best block.
#include <boost/test/unit_test.hpp>
#include <boost/foreach.hpp>

#include "main.h"
#include "txdb.h"

namespace {

// Nonces that give the two test blocks their proof of work (found by
// bestblock_grind_nonces below; the blocks' contents are fixed).
const unsigned int NONCE_B1 = 2108989;
const unsigned int NONCE_B2 = 723563;

// A proof-of-work block above pprev, at a fixed time.
CBlock TestPowBlock(const CBlockIndex* pprev, int64_t nExtra, unsigned int nNonce)
{
    CBlock block;
    block.nVersion = CBlock::CURRENT_VERSION;
    block.hashPrevBlock = pprev->GetBlockHash();
    block.nTime = pprev->nTime + 600;
    block.nBits = GetNextTargetRequired(pprev, false, block.nTime);
    block.nNonce = nNonce;
    CTransaction tx;
    tx.nTime = block.nTime;
    tx.vin.resize(1);
    tx.vin[0].prevout.SetNull();
    tx.vin[0].scriptSig = CScript() << (int64_t)(pprev->nHeight + 1) << OP_0;
    tx.vout.resize(1);
    tx.vout[0].nValue = GetProofOfWorkReward(pprev->nHeight + 1, 0) + nExtra;
    tx.vout[0].scriptPubKey = CScript() << OP_TRUE;
    block.vtx.push_back(tx);
    block.hashMerkleRoot = block.BuildMerkleTree();
    return block;
}

bool HasWork(const CBlock& block)
{
    CBigNum bnTarget;
    bnTarget.SetCompact(block.nBits);
    return block.GetPoWHash() <= bnTarget.getuint256();
}

// An index entry for block, with the fields SetBestChain reads; written to
// the block file only when fToDisk.
CBlockIndex* NewIndex(CBlock& block, CBlockIndex* pprev, bool fToDisk, std::vector<CBlockIndex*>& vIndex)
{
    unsigned int nFile = 0, nBlockPos = 0;
    if (fToDisk)
        BOOST_REQUIRE(block.WriteToDisk(nFile, nBlockPos));
    CBlockIndex* pindex = new CBlockIndex(nFile, nBlockPos, block);
    vIndex.push_back(pindex);
    pindex->pprev = pprev;
    pindex->nHeight = pprev->nHeight + 1;
    pindex->nChainTrust = pprev->nChainTrust + pindex->GetBlockTrust();
    return pindex;
}

// Puts the chain back as it was: genesis only, connected.
struct ChainRestore
{
    CBlockIndex* pindexBestSaved;
    uint256 hashBestChainSaved;
    int nBestHeightSaved;
    uint256 nBestChainTrustSaved;
    std::string strMiscWarningSaved;
    std::vector<CBlockIndex*> vIndex;
    std::vector<uint256> vHash;

    ChainRestore() : pindexBestSaved(pindexBest), hashBestChainSaved(hashBestChain), nBestHeightSaved(nBestHeight),
                     nBestChainTrustSaved(nBestChainTrust), strMiscWarningSaved(strMiscWarning) {}
    CBlockIndex* Add(CBlock& block, CBlockIndex* pprev)
    {
        CBlockIndex* pindex = NewIndex(block, pprev, true, vIndex);
        uint256 hash = block.GetHash();
        vHash.push_back(hash);
        std::map<uint256, CBlockIndex*>::iterator mi = mapBlockIndex.insert(std::make_pair(hash, pindex)).first;
        pindex->phashBlock = &mi->first;
        return pindex;
    }
    ~ChainRestore()
    {
        // Disconnect whatever became connected above genesis, newest first.
        CTxDB txdb;
        while (pindexGenesisBlock->pnext)
        {
            CBlockIndex* pindexTop = pindexGenesisBlock;
            while (pindexTop->pnext)
                pindexTop = pindexTop->pnext;
            CBlock block;
            if (!block.ReadFromDisk(pindexTop) || !txdb.TxnBegin())
                break;
            block.DisconnectBlock(txdb, pindexTop);
            txdb.WriteHashBestChain(pindexTop->pprev->GetBlockHash());
            txdb.TxnCommit();
            pindexTop->pprev->pnext = NULL;
        }
        pindexBest = pindexBestSaved;
        hashBestChain = hashBestChainSaved;
        nBestHeight = nBestHeightSaved;
        nBestChainTrust = nBestChainTrustSaved;
        strMiscWarning = strMiscWarningSaved;
        BOOST_FOREACH(const uint256& hash, vHash)
            mapBlockIndex.erase(hash);
        BOOST_FOREACH(CBlockIndex* pindex, vIndex)
            delete pindex;
        ResetBlockLocatorCache();
    }
};

unsigned int Grind(CBlock& block)
{
    for (block.nNonce = 0; ; block.nNonce++)
        if (HasWork(block))
            return block.nNonce;
}

} // namespace

BOOST_AUTO_TEST_SUITE(bestblock_tests)

// Run once, explicitly, to find NONCE_B1 and NONCE_B2:
// test_pink2 --run_test=bestblock_tests/bestblock_grind_nonces
BOOST_AUTO_TEST_CASE(bestblock_grind_nonces, * boost::unit_test::disabled())
{
    LOCK(cs_main);
    std::vector<CBlockIndex*> vIndex;
    CBlock b1 = TestPowBlock(pindexGenesisBlock, 0, 0);
    unsigned int n1 = Grind(b1);
    uint256 hash1 = b1.GetHash();
    CBlockIndex* p1 = NewIndex(b1, pindexGenesisBlock, false, vIndex);
    p1->phashBlock = &hash1;
    CBlock b2 = TestPowBlock(p1, 1, 0);
    unsigned int n2 = Grind(b2);
    BOOST_TEST_MESSAGE("NONCE_B1 = " << n1 << ", NONCE_B2 = " << n2);
    printf("NONCE_B1 = %u, NONCE_B2 = %u\n", n1, n2);
    BOOST_FOREACH(CBlockIndex* pindex, vIndex)
        delete pindex;
}

// The best block is the last block SetBestChain connected.
BOOST_AUTO_TEST_CASE(best_block_is_last_connected)
{
    LOCK(cs_main);
    BOOST_REQUIRE(pindexBest == pindexGenesisBlock);
    ChainRestore restore;

    CBlock b1 = TestPowBlock(pindexGenesisBlock, 0, NONCE_B1);
    BOOST_REQUIRE(HasWork(b1));
    CBlockIndex* p1 = restore.Add(b1, pindexGenesisBlock);
    CBlock b2 = TestPowBlock(p1, 1, NONCE_B2);
    BOOST_REQUIRE(HasWork(b2));
    CBlockIndex* p2 = restore.Add(b2, p1);
    BOOST_REQUIRE(p1->nChainTrust > pindexBest->nChainTrust);

    CTxDB txdb;
    b2.SetBestChain(txdb, p2);

    BOOST_CHECK_MESSAGE(pindexBest == p1, "best block at height " << pindexBest->nHeight);
    BOOST_CHECK(hashBestChain == p1->GetBlockHash());
    BOOST_CHECK_EQUAL(nBestHeight, 1);
    BOOST_CHECK(pindexGenesisBlock->pnext == p1);
    BOOST_CHECK(p1->pnext == NULL);
    uint256 hashOnDisk;
    BOOST_CHECK(txdb.ReadHashBestChain(hashOnDisk));
    BOOST_CHECK(hashOnDisk == p1->GetBlockHash());
}

BOOST_AUTO_TEST_SUITE_END()
