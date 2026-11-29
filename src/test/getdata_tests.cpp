// Tests for how getdata requests are answered.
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
struct GetDataPeer
{
    int sv[2];
    CNode* pnode;
    GetDataPeer()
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
    ~GetDataPeer()
    {
        pnode->vSendMsg.clear();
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
    // Commands of the messages the node has sent so far.
    std::vector<std::string> Sent()
    {
        std::vector<std::string> vCommand;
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
            vCommand.push_back(std::string(strRead.data() + 4, strnlen(strRead.data() + 4, 12)));
            strRead.erase(0, 24 + nSize);
        }
        return vCommand;
    }
    std::string strRead;
};

CDataStream GetData(const std::vector<CInv>& vInv)
{
    CDataStream ss(SER_NETWORK, PROTOCOL_VERSION);
    ss << vInv;
    return ss;
}

} // namespace

BOOST_AUTO_TEST_SUITE(getdata_tests)

BOOST_AUTO_TEST_CASE(getdata_blocks_answered_one_per_pass_in_order)
{
    GetDataPeer peer;
    CInv invGenesis(MSG_BLOCK, pindexGenesisBlock->GetBlockHash());
    peer.Queue("getdata", GetData(std::vector<CInv>(3, invGenesis)));
    CDataStream ssPing(SER_NETWORK, PROTOCOL_VERSION);
    ssPing << (uint64_t)42;
    peer.Queue("ping", ssPing);

    // Each pass answers one block; the ping waits behind the getdata.
    ProcessMessages(peer.pnode);
    BOOST_CHECK_EQUAL(peer.pnode->vRecvGetData.size(), 2U);
    BOOST_CHECK_EQUAL(peer.pnode->vRecvMsg.size(), 1U);
    ProcessMessages(peer.pnode);
    BOOST_CHECK_EQUAL(peer.pnode->vRecvGetData.size(), 1U);
    BOOST_CHECK_EQUAL(peer.pnode->vRecvMsg.size(), 1U);
    ProcessMessages(peer.pnode);
    BOOST_CHECK_EQUAL(peer.pnode->vRecvGetData.size(), 0U);
    ProcessMessages(peer.pnode);
    BOOST_CHECK_EQUAL(peer.pnode->vRecvMsg.size(), 0U);

    std::vector<std::string> vSent = peer.Sent();
    std::vector<std::string> vExpected;
    vExpected.push_back("block");
    vExpected.push_back("block");
    vExpected.push_back("block");
    vExpected.push_back("pong");
    BOOST_CHECK_EQUAL_COLLECTIONS(vSent.begin(), vSent.end(), vExpected.begin(), vExpected.end());
    BOOST_CHECK(!peer.pnode->fDisconnect);
}

BOOST_AUTO_TEST_CASE(getdata_other_entries_do_not_end_a_pass)
{
    GetDataPeer peer;
    std::vector<CInv> vInv;
    vInv.push_back(CInv(MSG_TX, GetRandHash()));
    vInv.push_back(CInv(MSG_TX, GetRandHash()));
    vInv.push_back(CInv(MSG_BLOCK, pindexGenesisBlock->GetBlockHash()));
    vInv.push_back(CInv(MSG_BLOCK, pindexGenesisBlock->GetBlockHash()));
    peer.Queue("getdata", GetData(vInv));

    // Unknown transactions are passed over in the same pass as the first block.
    ProcessMessages(peer.pnode);
    BOOST_CHECK_EQUAL(peer.pnode->vRecvGetData.size(), 1U);
    ProcessMessages(peer.pnode);
    BOOST_CHECK_EQUAL(peer.pnode->vRecvGetData.size(), 0U);
    std::vector<std::string> vSent = peer.Sent();
    BOOST_CHECK_EQUAL(vSent.size(), 2U);
}

BOOST_AUTO_TEST_CASE(getdata_unknown_block_ends_the_pass)
{
    GetDataPeer peer;
    std::vector<CInv> vInv;
    vInv.push_back(CInv(MSG_BLOCK, GetRandHash()));
    vInv.push_back(CInv(MSG_BLOCK, pindexGenesisBlock->GetBlockHash()));
    peer.Queue("getdata", GetData(vInv));
    ProcessMessages(peer.pnode);
    BOOST_CHECK_EQUAL(peer.pnode->vRecvGetData.size(), 1U);
    BOOST_CHECK(peer.Sent().empty());
    ProcessMessages(peer.pnode);
    BOOST_CHECK_EQUAL(peer.pnode->vRecvGetData.size(), 0U);
    BOOST_CHECK_EQUAL(peer.Sent().size(), 1U);
}

BOOST_AUTO_TEST_SUITE_END()
#endif
