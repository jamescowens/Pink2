// Tests for how a node leads a peer through the chain in batches.
#include <boost/test/unit_test.hpp>

#ifndef WIN32
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#include <arpa/inet.h>

#include "main.h"
#include "net.h"

namespace {

// A peer on one end of a socket pair; the test reads the other end.
struct SyncPeer
{
    int sv[2];
    CNode* pnode;
    std::string strRead;
    SyncPeer()
    {
        BOOST_REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        fcntl(sv[1], F_SETFL, O_NONBLOCK);
        struct in_addr ip;
        ip.s_addr = htonl(0x0f000001); // 15.0.0.1
        pnode = new CNode(sv[0], CAddress(CService(ip, 9134)), "", true);
        pnode->nVersion = PROTOCOL_VERSION;
        pnode->SetRecvVersion(PROTOCOL_VERSION);
        pnode->fSuccessfullyConnected = true;
    }
    ~SyncPeer()
    {
        pnode->vSendMsg.clear();
        delete pnode;
        close(sv[1]);
    }
    void Queue(const char* pszCommand, const CDataStream& ssPayload)
    {
        CDataStream ssMsg(SER_NETWORK, pnode->nRecvVersion);
        CMessageHeader hdr(pszCommand, ssPayload.size());
        uint256 hash = Hash(ssPayload.begin(), ssPayload.end());
        memcpy(&hdr.nChecksum, &hash, sizeof(hdr.nChecksum));
        ssMsg << hdr;
        if (ssPayload.size())
            ssMsg.write(&ssPayload[0], ssPayload.size());
        std::string strMsg = ssMsg.str();
        BOOST_REQUIRE(pnode->ReceiveMsgBytes(strMsg.data(), strMsg.size()));
    }
    // The messages the node has sent so far, as (command, payload).
    std::vector<std::pair<std::string, std::string> > Sent()
    {
        std::vector<std::pair<std::string, std::string> > vSent;
        char buf[65536];
        ssize_t n;
        while ((n = read(sv[1], buf, sizeof(buf))) > 0)
            strRead.append(buf, n);
        while (strRead.size() >= 24)
        {
            unsigned int nSize;
            memcpy(&nSize, strRead.data() + 16, 4);
            if (strRead.size() < 24 + nSize)
                break;
            vSent.push_back(std::make_pair(std::string(strRead.data() + 4, strnlen(strRead.data() + 4, 12)),
                                           strRead.substr(24, nSize)));
            strRead.erase(0, 24 + nSize);
        }
        return vSent;
    }
};

// The main chain as genesis (proof of work) and one proof-of-stake block
// above it, for as long as the object lives.
struct StakeTip
{
    CBlockIndex* pindexBestSaved;
    uint256 hashBestChainSaved;
    CBlockIndex* pnextGenesisSaved;
    uint256 hashTip;
    CBlockIndex indexTip;
    StakeTip() : pindexBestSaved(pindexBest), hashBestChainSaved(hashBestChain),
                 pnextGenesisSaved(pindexGenesisBlock->pnext), hashTip(GetRandHash())
    {
        ResetBlockLocatorCache();
        indexTip.phashBlock = &hashTip;
        indexTip.pprev = pindexGenesisBlock;
        indexTip.nHeight = 1;
        indexTip.SetProofOfStake();
        pindexGenesisBlock->pnext = &indexTip;
        pindexBest = &indexTip;
        hashBestChain = hashTip;
    }
    ~StakeTip()
    {
        pindexGenesisBlock->pnext = pnextGenesisSaved;
        pindexBest = pindexBestSaved;
        hashBestChain = hashBestChainSaved;
        ResetBlockLocatorCache(); // it may hold indexTip
    }
};

// StakeTip with a second proof-of-stake block on top: genesis, A1, A2 (the
// tip), with A1 in the block index.
struct StakeTip2 : StakeTip
{
    uint256 hashTip2;
    CBlockIndex indexTip2;
    StakeTip2() : hashTip2(GetRandHash())
    {
        indexTip2.phashBlock = &hashTip2;
        indexTip2.pprev = &indexTip;
        indexTip2.nHeight = 2;
        indexTip2.SetProofOfStake();
        indexTip.pnext = &indexTip2;
        mapBlockIndex[hashTip] = &indexTip;
        pindexBest = &indexTip2;
        hashBestChain = hashTip2;
    }
    ~StakeTip2()
    {
        mapBlockIndex.erase(hashTip);
        ResetBlockLocatorCache(); // it may hold indexTip2
    }
};

// A block on a side branch from genesis, known to the block index.
struct SideBlock
{
    uint256 hash;
    CBlockIndex index;
    SideBlock() : hash(GetRandHash())
    {
        index.phashBlock = &hash;
        index.pprev = pindexGenesisBlock;
        index.nHeight = 1;
        index.SetProofOfStake();
        mapBlockIndex[hash] = &index;
    }
    ~SideBlock() { mapBlockIndex.erase(hash); }
};

// A block held in the orphan store, its parent unknown.
struct HeldOrphan
{
    uint256 hash;
    HeldOrphan(const std::vector<unsigned char>& vSource)
    {
        CBlock block;
        block.hashPrevBlock = GetRandHash();
        block.nTime = 1700000000;
        CTransaction txCoinBase;
        txCoinBase.vin.resize(1);
        txCoinBase.vin[0].prevout.SetNull();
        txCoinBase.vout.resize(1);
        block.vtx.push_back(txCoinBase);
        block.hashMerkleRoot = block.BuildMerkleTree();
        BOOST_REQUIRE(AddOrphanBlock(block, vSource));
        hash = block.GetHash();
    }
    ~HeldOrphan() { EraseOrphanBlock(hash); }
};

// The getblocks requests among the sent messages, as (the first hash of the
// locator, the stop hash).
std::vector<std::pair<uint256, uint256> > GetBlocksRequests(const std::vector<std::pair<std::string, std::string> >& vSent)
{
    std::vector<std::pair<uint256, uint256> > vRequests;
    for (unsigned int i = 0; i < vSent.size(); i++)
    {
        if (vSent[i].first != "getblocks")
            continue;
        CDataStream ss(vSent[i].second.data(), vSent[i].second.data() + vSent[i].second.size(), SER_NETWORK, PROTOCOL_VERSION);
        int nVersion;
        std::vector<uint256> vHave;
        uint256 hashStop;
        ss >> nVersion >> vHave >> hashStop;
        BOOST_REQUIRE(!vHave.empty());
        vRequests.push_back(std::make_pair(vHave[0], hashStop));
    }
    return vRequests;
}

void QueueBlockInv(SyncPeer& peer, const uint256& hash)
{
    CDataStream ss(SER_NETWORK, PROTOCOL_VERSION);
    ss << std::vector<CInv>(1, CInv(MSG_BLOCK, hash));
    peer.Queue("inv", ss);
}

std::string Short(const uint256& hash)
{
    return hash.ToString().substr(0, 16);
}

} // namespace

BOOST_AUTO_TEST_SUITE(sync_tests)

// When a peer fetches the last block of a batch, the node names its best
// block, so that the peer asks for the next batch toward it.
BOOST_AUTO_TEST_CASE(batch_end_names_best_block)
{
    LOCK(cs_main);
    StakeTip tip;
    BOOST_REQUIRE(GetLastBlockIndex(pindexBest, false) == pindexGenesisBlock);

    SyncPeer peer;
    uint256 hashGenesis = pindexGenesisBlock->GetBlockHash();
    peer.pnode->hashContinue = hashGenesis;
    CDataStream ss(SER_NETWORK, PROTOCOL_VERSION);
    ss << std::vector<CInv>(1, CInv(MSG_BLOCK, hashGenesis));
    peer.Queue("getdata", ss);
    ProcessMessages(peer.pnode);

    std::vector<std::pair<std::string, std::string> > vSent = peer.Sent();
    BOOST_REQUIRE_EQUAL(vSent.size(), 2U);
    BOOST_CHECK_EQUAL(vSent[0].first, "block");
    BOOST_REQUIRE_EQUAL(vSent[1].first, "inv");
    CDataStream ssInv(vSent[1].second.data(), vSent[1].second.data() + vSent[1].second.size(), SER_NETWORK, PROTOCOL_VERSION);
    std::vector<CInv> vInv;
    ssInv >> vInv;
    BOOST_REQUIRE_EQUAL(vInv.size(), 1U);
    BOOST_CHECK_EQUAL(vInv[0].type, MSG_BLOCK);
    BOOST_CHECK_MESSAGE(vInv[0].hash == tip.hashTip, "inv names " << vInv[0].hash.ToString().substr(0, 16)
        << ", best block is " << tip.hashTip.ToString().substr(0, 16));
    BOOST_CHECK(peer.pnode->hashContinue == 0);
}

// A peer names, alone, a proof-of-work block we already have on our main
// chain: we ask for the blocks after our best block.
BOOST_AUTO_TEST_CASE(known_main_chain_block_asks_from_best_block)
{
    LOCK(cs_main);
    StakeTip tip;
    BOOST_REQUIRE(pindexGenesisBlock->IsInMainChain());

    SyncPeer peer;
    QueueBlockInv(peer, pindexGenesisBlock->GetBlockHash());
    ProcessMessages(peer.pnode);

    std::vector<std::pair<uint256, uint256> > vRequests = GetBlocksRequests(peer.Sent());
    BOOST_REQUIRE_EQUAL(vRequests.size(), 1U);
    BOOST_CHECK_MESSAGE(vRequests[0].first == tip.hashTip, "asks from " << Short(vRequests[0].first)
        << ", best block is " << Short(tip.hashTip));
    BOOST_CHECK(vRequests[0].second == 0);
}

// An answer to getblocks made only of blocks we have on our main chain, as a
// node on a long fork gets when the peer's chain leaves ours far below our
// tip: we ask for the blocks after the last one, as before, and so walk up
// to where the chains part.
BOOST_AUTO_TEST_CASE(known_blocks_inv_asks_from_last_block)
{
    LOCK(cs_main);
    StakeTip2 tip;
    SyncPeer peer;
    CDataStream ss(SER_NETWORK, PROTOCOL_VERSION);
    std::vector<CInv> vInv;
    vInv.push_back(CInv(MSG_BLOCK, pindexGenesisBlock->GetBlockHash()));
    vInv.push_back(CInv(MSG_BLOCK, tip.hashTip));
    ss << vInv;
    peer.Queue("inv", ss);
    ProcessMessages(peer.pnode);

    std::vector<std::pair<uint256, uint256> > vRequests = GetBlocksRequests(peer.Sent());
    BOOST_REQUIRE_EQUAL(vRequests.size(), 1U);
    BOOST_CHECK_MESSAGE(vRequests[0].first == tip.hashTip, "asks from " << Short(vRequests[0].first)
        << ", last block named is " << Short(tip.hashTip));
    BOOST_CHECK(vRequests[0].second == 0);
}

// A single proof-of-stake block we have on our main chain below our tip (a
// relay from a peer that is behind): we ask for the blocks after it, as before.
BOOST_AUTO_TEST_CASE(known_stake_block_asks_from_it)
{
    LOCK(cs_main);
    StakeTip2 tip;
    SyncPeer peer;
    QueueBlockInv(peer, tip.hashTip);
    ProcessMessages(peer.pnode);

    std::vector<std::pair<uint256, uint256> > vRequests = GetBlocksRequests(peer.Sent());
    BOOST_REQUIRE_EQUAL(vRequests.size(), 1U);
    BOOST_CHECK_MESSAGE(vRequests[0].first == tip.hashTip, "asks from " << Short(vRequests[0].first)
        << ", block named is " << Short(tip.hashTip));
    BOOST_CHECK(vRequests[0].second == 0);
}

// A block we have on a side branch: we ask for the blocks after it, as before,
// so that a node on a long side branch still learns the peer's chain.
BOOST_AUTO_TEST_CASE(known_side_branch_block_asks_from_it)
{
    LOCK(cs_main);
    StakeTip tip;
    SideBlock side;
    BOOST_REQUIRE(!side.index.IsInMainChain());

    SyncPeer peer;
    QueueBlockInv(peer, side.hash);
    ProcessMessages(peer.pnode);

    std::vector<std::pair<uint256, uint256> > vRequests = GetBlocksRequests(peer.Sent());
    BOOST_REQUIRE_EQUAL(vRequests.size(), 1U);
    BOOST_CHECK_MESSAGE(vRequests[0].first == side.hash, "asks from " << Short(vRequests[0].first)
        << ", side block is " << Short(side.hash));
    BOOST_CHECK(vRequests[0].second == 0);
}

// A peer names a block we hold as an orphan. We ask for the blocks after our
// best block, with no stop.
BOOST_AUTO_TEST_CASE(orphan_inv_asks_without_stop)
{
    LOCK(cs_main);
    StakeTip tip;
    SyncPeer peer;
    HeldOrphan orphan(peer.pnode->addr.GetGroup());

    QueueBlockInv(peer, orphan.hash);
    ProcessMessages(peer.pnode);

    std::vector<std::pair<uint256, uint256> > vRequests = GetBlocksRequests(peer.Sent());
    BOOST_REQUIRE_EQUAL(vRequests.size(), 1U);
    BOOST_CHECK(vRequests[0].first == tip.hashTip);
    BOOST_CHECK_MESSAGE(vRequests[0].second == 0, "stops at " << Short(vRequests[0].second)
        << ", orphan is " << Short(orphan.hash));
}

BOOST_AUTO_TEST_SUITE_END()
#endif
