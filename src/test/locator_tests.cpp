// Tests for building block locators.
#include <boost/test/unit_test.hpp>

#include "main.h"

namespace {

// A reference locator, built from pprev links alone.
std::vector<uint256> FullWalkLocator(const CBlockIndex* pindex)
{
    std::vector<uint256> vHave;
    int nStep = 1;
    while (pindex)
    {
        vHave.push_back(pindex->GetBlockHash());
        for (int i = 0; pindex && i < nStep; i++)
            pindex = pindex->pprev;
        if (vHave.size() > 10)
            nStep *= 2;
    }
    vHave.push_back((!fTestNet ? hashGenesisBlock : hashGenesisBlockTestNet));
    return vHave;
}

std::string Serialized(const CBlockLocator& locator)
{
    CDataStream ss(SER_NETWORK, PROTOCOL_VERSION);
    ss << locator;
    return ss.str();
}

bool SameAsFullWalk(const CBlockIndex* pindex)
{
    return Serialized(CBlockLocator(pindex)) == Serialized(CBlockLocator(FullWalkLocator(pindex)));
}

// Block indexes that are not in mapBlockIndex, linked by pprev.
struct TestChain
{
    std::vector<CBlockIndex*> vIndex;
    std::vector<uint256*> vHash;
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
        BOOST_FOREACH(CBlockIndex* p, vIndex)
            delete p;
        BOOST_FOREACH(uint256* p, vHash)
            delete p;
    }
};

struct LocatorSetup
{
    CBlockIndex* pindexBestSaved;
    LocatorSetup() : pindexBestSaved(pindexBest) { ResetBlockLocatorCache(); }
    ~LocatorSetup()
    {
        pindexBest = pindexBestSaved;
        ResetBlockLocatorCache();
    }
};

} // namespace

BOOST_FIXTURE_TEST_SUITE(locator_tests, LocatorSetup)

BOOST_AUTO_TEST_CASE(locator_null_is_genesis_only)
{
    BOOST_CHECK(Serialized(CBlockLocator((const CBlockIndex*)NULL)) == Serialized(CBlockLocator(FullWalkLocator(NULL))));
}

BOOST_AUTO_TEST_CASE(locator_same_as_full_walk)
{
    LOCK(cs_main);
    TestChain chain;
    CBlockIndex* pindex = chain.Add(NULL);
    std::vector<CBlockIndex*> vMain(1, pindex);
    for (int i = 1; i < 3000; i++)
        vMain.push_back(pindex = chain.Add(pindex));
    chain.MakeMain(pindex);

    // The tip first, which fills the cache, then lower blocks of the chain.
    BOOST_CHECK(SameAsFullWalk(vMain[2999]));
    int heights[] = {0, 1, 2, 9, 10, 11, 12, 13, 14, 20, 100, 1023, 1024, 2998};
    BOOST_FOREACH(int h, heights)
        BOOST_CHECK_MESSAGE(SameAsFullWalk(vMain[h]), "height " << h);

    // The chain grows.
    for (int i = 0; i < 50; i++)
        vMain.push_back(pindex = chain.Add(pindex));
    chain.MakeMain(pindex);
    BOOST_CHECK(SameAsFullWalk(vMain.back()));
    BOOST_CHECK(SameAsFullWalk(vMain[3020]));
}

BOOST_AUTO_TEST_CASE(locator_side_branch_and_reorganization)
{
    LOCK(cs_main);
    TestChain chain;
    CBlockIndex* pindex = chain.Add(NULL);
    std::vector<CBlockIndex*> vMain(1, pindex);
    for (int i = 1; i < 3000; i++)
        vMain.push_back(pindex = chain.Add(pindex));
    chain.MakeMain(pindex);
    BOOST_CHECK(SameAsFullWalk(vMain.back()));

    // A side branch from height 2,500, 600 blocks long: above the main tip.
    std::vector<CBlockIndex*> vSide;
    CBlockIndex* pside = vMain[2500];
    for (int i = 0; i < 600; i++)
        vSide.push_back(pside = chain.Add(pside));
    BOOST_CHECK(SameAsFullWalk(vSide.back()));
    BOOST_CHECK(SameAsFullWalk(vSide[10]));
    BOOST_CHECK(SameAsFullWalk(vMain.back()));
    BOOST_CHECK(SameAsFullWalk(vMain[2600]));

    // The side branch becomes the main chain.
    chain.MakeMain(vSide.back());
    BOOST_CHECK(SameAsFullWalk(vSide.back()));
    BOOST_CHECK(SameAsFullWalk(vMain.back()));
    BOOST_CHECK(SameAsFullWalk(vSide[300]));
    BOOST_CHECK(SameAsFullWalk(vMain[2400]));

    // And back again, longer.
    for (int i = 0; i < 700; i++)
        vMain.push_back(pindex = chain.Add(pindex));
    chain.MakeMain(pindex);
    BOOST_CHECK(SameAsFullWalk(vMain.back()));
    BOOST_CHECK(SameAsFullWalk(vSide.back()));
    BOOST_CHECK(SameAsFullWalk(vMain[3050]));
}

BOOST_AUTO_TEST_SUITE_END()
