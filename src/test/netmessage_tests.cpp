#include <boost/test/unit_test.hpp>

#include <string>
#include <vector>

#include "net.h"
#include "util.h"

// A complete P2P message (header and payload) as it arrives on the wire.
static std::string WireMessage(const char* pszCommand, const std::vector<char>& vPayload)
{
    CDataStream ssMsg(SER_NETWORK, INIT_PROTO_VERSION);
    CMessageHeader hdr(pszCommand, vPayload.size());
    uint256 hash = Hash(vPayload.begin(), vPayload.end());
    memcpy(&hdr.nChecksum, &hash, sizeof(hdr.nChecksum));
    ssMsg << hdr;
    if (!vPayload.empty())
        ssMsg.write(&vPayload[0], vPayload.size());
    return ssMsg.str();
}

static std::vector<char> Payload(unsigned int nSize)
{
    std::vector<char> v(nSize);
    for (unsigned int i = 0; i < nSize; i++)
        v[i] = (char)(i * 131 + (i >> 8));
    return v;
}

// Deliver strWire to a fresh node in pieces of nChunk bytes.
static void Deliver(CNode& node, const std::string& strWire, unsigned int nChunk)
{
    for (unsigned int nPos = 0; nPos < strWire.size(); nPos += nChunk)
    {
        unsigned int n = std::min(nChunk, (unsigned int)(strWire.size() - nPos));
        BOOST_REQUIRE(node.ReceiveMsgBytes(strWire.data() + nPos, n));
    }
}

BOOST_AUTO_TEST_SUITE(netmessage_tests)

BOOST_AUTO_TEST_CASE(message_reassembled_from_any_pieces)
{
    const unsigned int nSizes[] = {0, 1, 1000, 262143, 262144, 262145, 600000, 1000000};
    const unsigned int nChunks[] = {1, 7, 24, 25, 65536, 0x7fffffff};
    BOOST_FOREACH(unsigned int nSize, nSizes)
    {
        std::vector<char> vPayload = Payload(nSize);
        std::string strWire = WireMessage("test", vPayload);
        BOOST_FOREACH(unsigned int nChunk, nChunks)
        {
            if (nChunk < 24 && nSize > 1000)
                continue; // byte-at-a-time over large messages adds nothing
            CNode node(INVALID_SOCKET, CAddress(CService("10.0.1.1", 9134)), "", true);
            Deliver(node, strWire, nChunk);
            BOOST_REQUIRE_EQUAL(node.vRecvMsg.size(), 1U);
            const CNetMessage& msg = node.vRecvMsg.front();
            BOOST_CHECK(msg.complete());
            BOOST_CHECK_EQUAL(msg.hdr.nMessageSize, nSize);
            BOOST_REQUIRE_EQUAL(msg.vRecv.size(), nSize);
            BOOST_CHECK(std::equal(vPayload.begin(), vPayload.end(), msg.vRecv.begin()));
            BOOST_CHECK_EQUAL(node.GetTotalRecvSize(), nSize + 24);
        }
    }
}

BOOST_AUTO_TEST_CASE(messages_split_across_reads)
{
    std::vector<char> vA = Payload(300000), vB = Payload(5);
    std::string strWire = WireMessage("first", vA) + WireMessage("second", vB);
    CNode node(INVALID_SOCKET, CAddress(CService("10.0.1.2", 9134)), "", true);
    Deliver(node, strWire, 65536);
    BOOST_REQUIRE_EQUAL(node.vRecvMsg.size(), 2U);
    BOOST_CHECK(node.vRecvMsg[0].complete());
    BOOST_CHECK(node.vRecvMsg[1].complete());
    BOOST_CHECK_EQUAL(node.vRecvMsg[0].hdr.GetCommand(), "first");
    BOOST_CHECK_EQUAL(node.vRecvMsg[1].hdr.GetCommand(), "second");
    BOOST_CHECK(std::equal(vA.begin(), vA.end(), node.vRecvMsg[0].vRecv.begin()));
    BOOST_CHECK(std::equal(vB.begin(), vB.end(), node.vRecvMsg[1].vRecv.begin()));
}

BOOST_AUTO_TEST_CASE(message_over_max_size_refused)
{
    CMessageHeader hdr("test", MAX_SIZE + 1);
    CDataStream ss(SER_NETWORK, INIT_PROTO_VERSION);
    ss << hdr;
    std::string str = ss.str();
    CNode node(INVALID_SOCKET, CAddress(CService("10.0.1.3", 9134)), "", true);
    BOOST_CHECK(!node.ReceiveMsgBytes(str.data(), str.size()));
}

BOOST_AUTO_TEST_SUITE_END()
