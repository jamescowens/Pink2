// Tests for the check that a new block descends from the sync-checkpoint.
#include <boost/test/unit_test.hpp>
#include <boost/foreach.hpp>

#include "checkpoints.h"
#include "main.h"

namespace {

// Block indexes in mapBlockIndex for as long as the object lives: a main
// chain M[0] = genesis .. M[20] (the tip) with the sync-checkpoint at M[5],
// and side branches added with Branch().
struct SyncChain
{
    CBlockIndex* pindexBestSaved;
    uint256 hashBestChainSaved;
    uint256 hashSyncSaved;
    CBlockIndex* pnextGenesisSaved;
    std::vector<CBlockIndex*> vIndex;
    std::vector<uint256*> vHash;
    std::vector<CBlockIndex*> M;

    CBlockIndex* Add(CBlockIndex* pprev)
    {
        CBlockIndex* pindex = new CBlockIndex();
        uint256* phash = new uint256(GetRandHash());
        pindex->phashBlock = phash;
        pindex->pprev = pprev;
        pindex->nHeight = pprev->nHeight + 1;
        mapBlockIndex[*phash] = pindex;
        vIndex.push_back(pindex);
        vHash.push_back(phash);
        return pindex;
    }
    // A side branch of nLength blocks from pfork; returns its tip.
    CBlockIndex* Branch(CBlockIndex* pfork, int nLength)
    {
        CBlockIndex* pindex = pfork;
        for (int i = 0; i < nLength; i++)
            pindex = Add(pindex);
        return pindex;
    }
    SyncChain() : pindexBestSaved(pindexBest), hashBestChainSaved(hashBestChain),
                  hashSyncSaved(Checkpoints::hashSyncCheckpoint), pnextGenesisSaved(pindexGenesisBlock->pnext)
    {
        M.push_back(pindexGenesisBlock);
        for (int i = 1; i <= 20; i++)
        {
            M.push_back(Add(M.back()));
            M[i - 1]->pnext = M[i];
        }
        pindexBest = M.back();
        hashBestChain = pindexBest->GetBlockHash();
        LOCK(Checkpoints::cs_hashSyncCheckpoint);
        Checkpoints::hashSyncCheckpoint = M[5]->GetBlockHash();
    }
    ~SyncChain()
    {
        {
            LOCK(Checkpoints::cs_hashSyncCheckpoint);
            Checkpoints::hashSyncCheckpoint = hashSyncSaved;
        }
        pindexGenesisBlock->pnext = pnextGenesisSaved;
        pindexBest = pindexBestSaved;
        hashBestChain = hashBestChainSaved;
        BOOST_FOREACH(uint256* phash, vHash)
        {
            mapBlockIndex.erase(*phash);
            delete phash;
        }
        BOOST_FOREACH(CBlockIndex* pindex, vIndex)
            delete pindex;
    }
};

// A reference check that walks every block back to the sync-checkpoint's
// height; CheckSync must give the same verdict.
bool CheckSyncFullWalk(const uint256& hashBlock, const CBlockIndex* pindexPrev)
{
    int nHeight = pindexPrev->nHeight + 1;
    const CBlockIndex* pindexSync = mapBlockIndex[Checkpoints::hashSyncCheckpoint];
    if (nHeight > pindexSync->nHeight)
    {
        const CBlockIndex* pindex = pindexPrev;
        while (pindex->nHeight > pindexSync->nHeight)
            if (!(pindex = pindex->pprev))
                return false;
        if (pindex->nHeight < pindexSync->nHeight || pindex->GetBlockHash() != Checkpoints::hashSyncCheckpoint)
            return false;
    }
    if (nHeight == pindexSync->nHeight && hashBlock != Checkpoints::hashSyncCheckpoint)
        return false;
    if (nHeight < pindexSync->nHeight && !mapBlockIndex.count(hashBlock))
        return false;
    return true;
}

// Makes the branch ending at pindex the main chain, pindex its tip.
void MakeMain(SyncChain& chain, CBlockIndex* pindex)
{
    BOOST_FOREACH(CBlockIndex* p, chain.vIndex)
        p->pnext = NULL;
    pindexGenesisBlock->pnext = NULL;
    for (CBlockIndex* p = pindex; p->pprev; p = p->pprev)
        p->pprev->pnext = p;
    pindexBest = pindex;
    hashBestChain = pindex->GetBlockHash();
}

void SetSync(const CBlockIndex* pindex)
{
    LOCK(Checkpoints::cs_hashSyncCheckpoint);
    Checkpoints::hashSyncCheckpoint = pindex->GetBlockHash();
}

} // namespace

BOOST_AUTO_TEST_SUITE(checksync_tests)

// A block on a side branch that leaves the main chain above the
// sync-checkpoint passes, and the check walks back only to the main chain:
// here the main chain below the fork is cut, which the walk must not reach.
BOOST_AUTO_TEST_CASE(checksync_walk_stops_at_main_chain)
{
    LOCK(cs_main);
    SyncChain chain;
    CBlockIndex* pside = chain.Branch(chain.M[15], 3);
    BOOST_REQUIRE(!pside->IsInMainChain());
    chain.M[10]->pprev = NULL;
    BOOST_CHECK(Checkpoints::CheckSync(GetRandHash(), pside));
}

// A side branch that leaves the main chain below the sync-checkpoint fails,
// as does one that holds another block at the sync-checkpoint's height.
BOOST_AUTO_TEST_CASE(checksync_side_branch_not_from_sync_checkpoint)
{
    LOCK(cs_main);
    SyncChain chain;
    CBlockIndex* pbelow = chain.Branch(chain.M[3], 6);
    BOOST_CHECK(!Checkpoints::CheckSync(GetRandHash(), pbelow));
    CBlockIndex* psibling = chain.Branch(chain.M[4], 2);
    BOOST_CHECK(!Checkpoints::CheckSync(GetRandHash(), psibling));
}

// The main chain: a block above the sync-checkpoint passes; at its height
// only the sync-checkpoint itself passes.
BOOST_AUTO_TEST_CASE(checksync_main_chain)
{
    LOCK(cs_main);
    SyncChain chain;
    BOOST_CHECK(Checkpoints::CheckSync(GetRandHash(), chain.M[20]));
    BOOST_CHECK(Checkpoints::CheckSync(GetRandHash(), chain.M[5]));
    BOOST_CHECK(!Checkpoints::CheckSync(GetRandHash(), chain.M[4]));
    BOOST_CHECK(Checkpoints::CheckSync(chain.M[5]->GetBlockHash(), chain.M[4]));
}

// The sync-checkpoint off the main chain, on a side branch from M[3]: the
// main chain fails above it, its own branch passes.
BOOST_AUTO_TEST_CASE(checksync_sync_checkpoint_off_main_chain)
{
    LOCK(cs_main);
    SyncChain chain;
    CBlockIndex* pside = chain.Branch(chain.M[3], 3); // heights 4, 5, 6
    SetSync(pside->pprev);                             // height 5
    BOOST_CHECK(!Checkpoints::CheckSync(GetRandHash(), chain.M[20]));
    BOOST_CHECK(Checkpoints::CheckSync(GetRandHash(), pside));
    BOOST_CHECK(!Checkpoints::CheckSync(GetRandHash(), chain.M[4]));
}

// The sync-checkpoint at the tip: a sibling branch fails, the tip passes;
// and a branch that leaves the main chain at the sync-checkpoint passes.
BOOST_AUTO_TEST_CASE(checksync_sync_checkpoint_at_tip_and_fork_at_it)
{
    LOCK(cs_main);
    SyncChain chain;
    CBlockIndex* pfromSync = chain.Branch(chain.M[5], 3);
    BOOST_CHECK(Checkpoints::CheckSync(GetRandHash(), pfromSync));

    SetSync(chain.M[20]);
    CBlockIndex* psibling = chain.Branch(chain.M[19], 2); // heights 20, 21
    BOOST_CHECK(!Checkpoints::CheckSync(GetRandHash(), psibling));
    BOOST_CHECK(Checkpoints::CheckSync(GetRandHash(), chain.M[20]));
}

// On random block trees, with the main chain and the sync-checkpoint
// anywhere, the check gives the same verdict as the full walk for every
// parent, for a new block, the sync-checkpoint itself and a known block.
BOOST_AUTO_TEST_CASE(checksync_same_as_full_walk)
{
    LOCK(cs_main);
    for (int nTree = 0; nTree < 200; nTree++)
    {
        SyncChain chain;
        std::vector<CBlockIndex*> vAll(chain.M.begin(), chain.M.end());
        for (int i = 0; i < 40; i++)
        {
            // A parent among the newest blocks, so that branches run deep.
            int nFrom = std::max(0, (int)vAll.size() - 12);
            vAll.push_back(chain.Add(vAll[nFrom + GetRand(vAll.size() - nFrom)]));
        }
        MakeMain(chain, vAll[1 + GetRand(vAll.size() - 1)]);
        const CBlockIndex* pindexSync = vAll[GetRand(vAll.size())];
        SetSync(pindexSync);

        BOOST_FOREACH(const CBlockIndex* pindexPrev, vAll)
        {
            uint256 vHash[3] = { GetRandHash(), pindexSync->GetBlockHash(), vAll[GetRand(vAll.size())]->GetBlockHash() };
            for (int h = 0; h < 3; h++)
                BOOST_CHECK_MESSAGE(Checkpoints::CheckSync(vHash[h], pindexPrev) == CheckSyncFullWalk(vHash[h], pindexPrev),
                    "tree " << nTree << ": parent at " << pindexPrev->nHeight << (pindexPrev->IsInMainChain() ? " (main)" : " (side)")
                    << ", sync-checkpoint at " << pindexSync->nHeight << (pindexSync->IsInMainChain() ? " (main)" : " (side)"));
        }
    }
}

BOOST_AUTO_TEST_SUITE_END()
