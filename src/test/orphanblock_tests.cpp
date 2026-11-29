// Tests for the store of blocks whose parent is not yet known.
#include <boost/test/unit_test.hpp>

#include "main.h"
#include "netbase.h"

extern std::multimap<uint256, CBlock*> mapOrphanBlocksByPrev;
extern std::set<std::pair<COutPoint, unsigned int> > setStakeSeenOrphan;

namespace {

// The network group of a peer at 13.n.0.1: a different group for each n < 256.
std::vector<unsigned char> TestSource(unsigned int n)
{
    struct in_addr ip;
    ip.s_addr = htonl(0x0d000001 | ((n & 0xff) << 16));
    return CNetAddr(ip).GetGroup();
}

const std::vector<unsigned char> LOCAL_SOURCE;

// A block with a parent nobody has. nPad adds a transaction of about that
// many bytes; fStake gives it the coinstake shape.
CBlock TestBlock(size_t nPad = 0, bool fStake = false)
{
    CBlock block;
    block.hashPrevBlock = GetRandHash();
    block.nTime = 1700000000;

    CTransaction txCoinBase;
    txCoinBase.vin.resize(1);
    txCoinBase.vin[0].prevout.SetNull();
    uint256 r = GetRandHash(); // a distinct block, even with the same parent
    txCoinBase.vin[0].scriptSig = CScript() << std::vector<unsigned char>(r.begin(), r.end());
    txCoinBase.vout.resize(1);
    block.vtx.push_back(txCoinBase);

    if (fStake)
    {
        CTransaction txCoinStake;
        txCoinStake.vin.resize(1);
        txCoinStake.vin[0].prevout = COutPoint(GetRandHash(), 1);
        txCoinStake.vout.resize(2);
        txCoinStake.vout[0].SetEmpty();
        txCoinStake.vout[1].nValue = COIN;
        txCoinStake.nTime = block.nTime;
        block.vtx.push_back(txCoinStake);
    }
    if (nPad)
    {
        CTransaction txPad;
        txPad.vin.resize(1);
        txPad.vin[0].prevout = COutPoint(GetRandHash(), 0);
        txPad.vin[0].scriptSig = CScript() << std::vector<unsigned char>(nPad, 0x51);
        txPad.vout.resize(1);
        block.vtx.push_back(txPad);
    }
    block.hashMerkleRoot = block.BuildMerkleTree();
    return block;
}

CBlock TestChild(const CBlock& parent)
{
    CBlock block = TestBlock();
    block.hashPrevBlock = parent.GetHash();
    return block;
}

unsigned int BlockSize(const CBlock& block)
{
    return ::GetSerializeSize(block, SER_NETWORK, PROTOCOL_VERSION);
}

void CheckStoreConsistent()
{
    BOOST_CHECK_EQUAL(mapOrphanBlocks.size(), mapOrphanBlocksByPrev.size());
    BOOST_CHECK_LE(GetOrphanBlocksCount(), mapOrphanBlocks.size());
    BOOST_CHECK_LE(GetOrphanBlocksCount(), MAX_ORPHAN_BLOCKS);
    BOOST_CHECK_LE(GetOrphanBlocksSize(), (uint64_t)MAX_ORPHAN_BLOCKS_SIZE);
}

void ClearOrphanBlocks()
{
    LOCK(cs_main);
    while (!mapOrphanBlocks.empty())
        BOOST_REQUIRE(EraseOrphanBlock(mapOrphanBlocks.begin()->first));
    BOOST_REQUIRE_EQUAL(GetOrphanBlocksCount(), 0U);
    BOOST_REQUIRE_EQUAL(GetOrphanBlocksSize(), 0U);
}

struct OrphanBlockSetup
{
    OrphanBlockSetup() { ClearOrphanBlocks(); }
    ~OrphanBlockSetup() { ClearOrphanBlocks(); }
};

std::vector<uint256> vAccepted;
uint256 hashRefuse;
bool RecordAccept(CBlock* pblock)
{
    vAccepted.push_back(pblock->GetHash());
    return pblock->GetHash() != hashRefuse;
}

} // namespace

BOOST_FIXTURE_TEST_SUITE(orphanblock_tests, OrphanBlockSetup)

BOOST_AUTO_TEST_CASE(orphan_store_add_and_erase)
{
    LOCK(cs_main);
    CBlock a = TestBlock(), b = TestBlock(), c = TestBlock(1000);
    BOOST_REQUIRE(AddOrphanBlock(a, TestSource(1)));
    BOOST_REQUIRE(AddOrphanBlock(b, TestSource(1)));
    BOOST_REQUIRE(AddOrphanBlock(c, TestSource(2)));
    BOOST_CHECK(!AddOrphanBlock(a, TestSource(3))); // already held
    BOOST_CHECK_EQUAL(mapOrphanBlocks.size(), 3U);
    BOOST_CHECK_EQUAL(GetOrphanBlocksCount(), 3U);
    BOOST_CHECK_EQUAL(GetOrphanBlocksSize(), (uint64_t)BlockSize(a) + BlockSize(b) + BlockSize(c));
    BOOST_CHECK(mapOrphanBlocksByPrev.count(c.hashPrevBlock));
    CheckStoreConsistent();

    BOOST_CHECK(EraseOrphanBlock(c.GetHash()));
    BOOST_CHECK_EQUAL(mapOrphanBlocks.size(), 2U);
    BOOST_CHECK(!mapOrphanBlocksByPrev.count(c.hashPrevBlock));
    BOOST_CHECK_EQUAL(GetOrphanBlocksSize(), (uint64_t)BlockSize(a) + BlockSize(b));
    BOOST_CHECK(!EraseOrphanBlock(c.GetHash())); // no longer held
    BOOST_CHECK_EQUAL(mapOrphanBlocks.size(), 2U);
    CheckStoreConsistent();
}

BOOST_AUTO_TEST_CASE(orphan_store_siblings_keep_their_index)
{
    LOCK(cs_main);
    CBlock a = TestBlock(), b = TestBlock();
    b.hashPrevBlock = a.hashPrevBlock;
    BOOST_REQUIRE(AddOrphanBlock(a, TestSource(1)));
    BOOST_REQUIRE(AddOrphanBlock(b, TestSource(1)));
    BOOST_CHECK_EQUAL(mapOrphanBlocksByPrev.count(a.hashPrevBlock), 2U);
    EraseOrphanBlock(a.GetHash());
    BOOST_REQUIRE_EQUAL(mapOrphanBlocksByPrev.count(a.hashPrevBlock), 1U);
    BOOST_CHECK(mapOrphanBlocksByPrev.find(a.hashPrevBlock)->second->GetHash() == b.GetHash());
}

BOOST_AUTO_TEST_CASE(orphan_store_stake_marker)
{
    LOCK(cs_main);
    CBlock a = TestBlock(0, true);
    BOOST_REQUIRE(a.IsProofOfStake());
    BOOST_REQUIRE(AddOrphanBlock(a, TestSource(1)));
    BOOST_CHECK(setStakeSeenOrphan.count(a.GetProofOfStake()));
    EraseOrphanBlock(a.GetHash());
    BOOST_CHECK(!setStakeSeenOrphan.count(a.GetProofOfStake()));
}

BOOST_AUTO_TEST_CASE(orphan_store_local_blocks_not_limited)
{
    LOCK(cs_main);
    for (unsigned int i = 0; i < MAX_ORPHAN_BLOCKS + 5; i++)
        BOOST_REQUIRE(AddOrphanBlock(TestBlock(), LOCAL_SOURCE));
    BOOST_CHECK_EQUAL(mapOrphanBlocks.size(), (size_t)MAX_ORPHAN_BLOCKS + 5);
    BOOST_CHECK_EQUAL(GetOrphanBlocksCount(), 0U);
    BOOST_CHECK_EQUAL(GetOrphanBlocksSize(), 0U);

    // A peer's block still has the whole allowance, and no local block goes.
    BOOST_REQUIRE(AddOrphanBlock(TestBlock(), TestSource(1)));
    BOOST_CHECK_EQUAL(mapOrphanBlocks.size(), (size_t)MAX_ORPHAN_BLOCKS + 6);
    BOOST_CHECK_EQUAL(GetOrphanBlocksCount(), 1U);
}

BOOST_AUTO_TEST_CASE(orphan_store_count_limit_one_source)
{
    LOCK(cs_main);
    std::vector<uint256> vHash;
    for (unsigned int i = 0; i < MAX_ORPHAN_BLOCKS + 5; i++)
    {
        CBlock block = TestBlock();
        vHash.push_back(block.GetHash());
        bool fStored = AddOrphanBlock(block, TestSource(1)) != NULL;
        BOOST_CHECK_EQUAL(fStored, i < MAX_ORPHAN_BLOCKS);
    }
    BOOST_CHECK_EQUAL(GetOrphanBlocksCount(), MAX_ORPHAN_BLOCKS);
    // The blocks already held stay; the ones past the limit are not stored.
    BOOST_CHECK(mapOrphanBlocks.count(vHash.front()));
    BOOST_CHECK(mapOrphanBlocks.count(vHash[MAX_ORPHAN_BLOCKS - 1]));
    BOOST_CHECK(!mapOrphanBlocks.count(vHash.back()));
    CheckStoreConsistent();
}

BOOST_AUTO_TEST_CASE(orphan_store_count_limit_takes_from_largest_source)
{
    LOCK(cs_main);
    std::vector<uint256> vHash;
    for (unsigned int i = 0; i < MAX_ORPHAN_BLOCKS - 1; i++)
    {
        CBlock block = TestBlock();
        vHash.push_back(block.GetHash());
        BOOST_REQUIRE(AddOrphanBlock(block, TestSource(1)));
    }
    CBlock b1 = TestBlock(), b2 = TestBlock();
    BOOST_REQUIRE(AddOrphanBlock(b1, TestSource(2)));
    BOOST_CHECK_EQUAL(GetOrphanBlocksCount(), MAX_ORPHAN_BLOCKS);

    // Full: the next block from the second source takes the place of the
    // first source's newest.
    BOOST_REQUIRE(AddOrphanBlock(b2, TestSource(2)));
    BOOST_CHECK_EQUAL(GetOrphanBlocksCount(), MAX_ORPHAN_BLOCKS);
    BOOST_CHECK(mapOrphanBlocks.count(b1.GetHash()));
    BOOST_CHECK(mapOrphanBlocks.count(b2.GetHash()));
    BOOST_CHECK(mapOrphanBlocks.count(vHash.front()));
    BOOST_CHECK(!mapOrphanBlocks.count(vHash.back()));

    // The first source, still the largest, cannot push anything else out.
    BOOST_CHECK(!AddOrphanBlock(TestBlock(), TestSource(1)));
    BOOST_CHECK_EQUAL(GetOrphanBlocksCount(), MAX_ORPHAN_BLOCKS);
    CheckStoreConsistent();
}

BOOST_AUTO_TEST_CASE(orphan_store_many_sources_one_block_each)
{
    LOCK(cs_main);
    // A full store where every source holds one block still takes a block
    // from a new source.
    for (unsigned int i = 0; i < MAX_ORPHAN_BLOCKS; i++)
    {
        struct in_addr ip;
        ip.s_addr = htonl(((20 + i / 256) << 24) | ((i % 256) << 16) | 1); // 20.0.0.1 to 23.231.0.1: one group each
        BOOST_REQUIRE(AddOrphanBlock(TestBlock(), CNetAddr(ip).GetGroup()));
    }
    BOOST_CHECK_EQUAL(GetOrphanBlocksCount(), MAX_ORPHAN_BLOCKS);
    BOOST_CHECK_EQUAL(mapOrphanBlocks.size(), (size_t)MAX_ORPHAN_BLOCKS);
    CBlock block = TestBlock();
    BOOST_CHECK(AddOrphanBlock(block, TestSource(1)));
    BOOST_CHECK(mapOrphanBlocks.count(block.GetHash()));
    BOOST_CHECK_EQUAL(GetOrphanBlocksCount(), MAX_ORPHAN_BLOCKS);
    CheckStoreConsistent();
}

BOOST_AUTO_TEST_CASE(orphan_store_size_limit_takes_from_largest_source)
{
    LOCK(cs_main);
    const size_t nPad = 900 * 1000;
    std::vector<uint256> vHash;
    unsigned int nStored = 0;
    for (unsigned int i = 0; i < 80; i++)
    {
        CBlock block = TestBlock(nPad);
        vHash.push_back(block.GetHash());
        if (AddOrphanBlock(block, TestSource(1)))
            nStored++;
        BOOST_CHECK_LE(GetOrphanBlocksSize(), (uint64_t)MAX_ORPHAN_BLOCKS_SIZE);
    }
    BOOST_CHECK_EQUAL(nStored, MAX_ORPHAN_BLOCKS_SIZE / BlockSize(TestBlock(nPad)));
    BOOST_CHECK_EQUAL(GetOrphanBlocksCount(), nStored);

    // A block from another source that does not fit in what is left takes
    // the place of the large source's newest.
    CBlock b = TestBlock(600 * 1000);
    BOOST_REQUIRE_GT(GetOrphanBlocksSize() + BlockSize(b), (uint64_t)MAX_ORPHAN_BLOCKS_SIZE);
    BOOST_REQUIRE(AddOrphanBlock(b, TestSource(2)));
    BOOST_CHECK(mapOrphanBlocks.count(b.GetHash()));
    BOOST_CHECK(!mapOrphanBlocks.count(vHash[nStored - 1]));
    BOOST_CHECK(mapOrphanBlocks.count(vHash.front()));
    CheckStoreConsistent();
}

BOOST_AUTO_TEST_CASE(orphan_store_refuses_before_giving_up_anything)
{
    LOCK(cs_main);
    // The count is full, and the second source would hold the most bytes.
    std::vector<uint256> vHash;
    for (unsigned int i = 0; i < MAX_ORPHAN_BLOCKS - 1; i++)
    {
        CBlock block = TestBlock();
        vHash.push_back(block.GetHash());
        BOOST_REQUIRE(AddOrphanBlock(block, TestSource(1)));
    }
    BOOST_REQUIRE(AddOrphanBlock(TestBlock(30 * 1000 * 1000), TestSource(2)));
    BOOST_REQUIRE_EQUAL(GetOrphanBlocksCount(), MAX_ORPHAN_BLOCKS);

    BOOST_CHECK(!AddOrphanBlock(TestBlock(25 * 1000 * 1000), TestSource(2)));
    BOOST_CHECK_EQUAL(GetOrphanBlocksCount(), MAX_ORPHAN_BLOCKS);
    BOOST_FOREACH(const uint256& hash, vHash)
        BOOST_CHECK(mapOrphanBlocks.count(hash));
    CheckStoreConsistent();
}

BOOST_AUTO_TEST_CASE(orphan_store_connects_in_order)
{
    LOCK(cs_main);
    // P (not held) -> A, B, C stored in that order; A -> A1, A2; B -> B1.
    CBlock p = TestBlock();
    CBlock a = TestChild(p), b = TestChild(p), c = TestChild(p);
    CBlock a1 = TestChild(a), a2 = TestChild(a), b1 = TestChild(b);
    BOOST_REQUIRE(AddOrphanBlock(a1, TestSource(1)));
    BOOST_REQUIRE(AddOrphanBlock(a, TestSource(2)));
    BOOST_REQUIRE(AddOrphanBlock(b1, TestSource(1)));
    BOOST_REQUIRE(AddOrphanBlock(b, TestSource(1)));
    BOOST_REQUIRE(AddOrphanBlock(a2, LOCAL_SOURCE));
    BOOST_REQUIRE(AddOrphanBlock(c, TestSource(3)));

    vAccepted.clear();
    hashRefuse = b.GetHash();
    ConnectOrphanBlocks(p.GetHash(), RecordAccept);

    std::vector<uint256> vExpected;
    vExpected.push_back(a.GetHash());
    vExpected.push_back(b.GetHash());
    vExpected.push_back(c.GetHash());
    vExpected.push_back(a1.GetHash());
    vExpected.push_back(a2.GetHash());
    std::string strAccepted, strExpected;
    BOOST_FOREACH(const uint256& hash, vAccepted)
        strAccepted += hash.ToString().substr(0, 8) + " ";
    BOOST_FOREACH(const uint256& hash, vExpected)
        strExpected += hash.ToString().substr(0, 8) + " ";
    BOOST_CHECK_EQUAL(strAccepted, strExpected);

    // The refused block's child stays held; everything passed is let go.
    BOOST_CHECK_EQUAL(mapOrphanBlocks.size(), 1U);
    BOOST_CHECK(mapOrphanBlocks.count(b1.GetHash()));
    BOOST_CHECK_EQUAL(GetOrphanBlocksCount(), 1U);
    CheckStoreConsistent();
}

BOOST_AUTO_TEST_SUITE_END()
