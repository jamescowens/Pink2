#include <boost/test/unit_test.hpp>
#include <boost/filesystem.hpp>

#include <cstdio>
#include <string>
#include <vector>

#include "addrman.h"
#include "db.h"
#include "main.h"
#include "net.h"
#include "util.h"

// Feed one complete P2P message to a node, as ThreadSocketHandler would, and
// let the message handler process it.
static void ReceiveAndProcess(CNode& node, const char* pszCommand, const CDataStream& ssPayload)
{
    CDataStream ssMsg(SER_NETWORK, INIT_PROTO_VERSION);
    CMessageHeader hdr(pszCommand, ssPayload.size());
    uint256 hash = Hash(ssPayload.begin(), ssPayload.end());
    memcpy(&hdr.nChecksum, &hash, sizeof(hdr.nChecksum));
    ssMsg << hdr;
    ssMsg.write(&ssPayload[0], ssPayload.size());
    std::string strMsg = ssMsg.str();
    BOOST_REQUIRE(node.ReceiveMsgBytes(strMsg.data(), strMsg.size()));
    ProcessMessages(&node);
}

// A version message as a peer sends it: before the handshake, both sides
// serialize at INIT_PROTO_VERSION, so the addresses carry no timestamp.
static CDataStream VersionPayload(const std::string& strSubVer)
{
    CDataStream ss(SER_NETWORK, INIT_PROTO_VERSION);
    CAddress addrMe(CService("10.0.0.2", 9134));
    CAddress addrFrom(CService("10.0.0.1", 9134));
    uint64_t nNonce = 12345;
    int nStartingHeight = 0;
    ss << PROTOCOL_VERSION << (uint64_t)NODE_NETWORK << GetAdjustedTime() << addrMe << addrFrom << nNonce << strSubVer << nStartingHeight;
    return ss;
}

BOOST_AUTO_TEST_SUITE(net_tests)

BOOST_AUTO_TEST_CASE(sanitize_string)
{
    BOOST_CHECK_EQUAL(SanitizeString("/Pinkcoin:2.4.1/"), "/Pinkcoin:2.4.1/");
    BOOST_CHECK_EQUAL(SanitizeString("a b.c,d;e-f_g/h:i?j@k(l)m"), "a b.c,d;e-f_g/h:i?j@k(l)m");
    BOOST_CHECK_EQUAL(SanitizeString(std::string("x\ny\rz\t%s<b>\"'\\") + '\0' + "\x7f\xff"), "xyzsb");
    BOOST_CHECK_EQUAL(SanitizeString(""), "");
}

BOOST_AUTO_TEST_CASE(version_subversion_kept_short)
{
    std::string strSent = "/Pinkcoin:2.4.1/" + std::string(1000, 'x');
    CNode node(INVALID_SOCKET, CAddress(CService("10.0.0.1", 9134)), "", true);
    ReceiveAndProcess(node, "version", VersionPayload(strSent));

    BOOST_CHECK_EQUAL(node.nVersion, PROTOCOL_VERSION);
    BOOST_CHECK_EQUAL(node.strSubVer.size(), 256U);
    BOOST_CHECK(node.strSubVer == strSent.substr(0, 256));
}

BOOST_AUTO_TEST_CASE(version_subversion_short_unchanged)
{
    std::string strSent = "/Pinkcoin:2.4.1/";
    CNode node(INVALID_SOCKET, CAddress(CService("10.0.0.3", 9134)), "", true);
    ReceiveAndProcess(node, "version", VersionPayload(strSent));

    BOOST_CHECK_EQUAL(node.nVersion, PROTOCOL_VERSION);
    BOOST_CHECK_EQUAL(node.strSubVer, strSent);
}

BOOST_AUTO_TEST_CASE(version_subversion_shown_clean)
{
    // The kept string is what alerts match; logs and getpeerinfo get the
    // clean copy.
    std::string strSent = "/Pink\ncoin:%s/<b>";
    CNode node(INVALID_SOCKET, CAddress(CService("10.0.0.4", 9134)), "", true);
    ReceiveAndProcess(node, "version", VersionPayload(strSent));

    BOOST_CHECK_EQUAL(node.strSubVer, strSent);
    BOOST_CHECK_EQUAL(node.cleanSubVer, "/Pinkcoin:s/b");
    CNodeStats stats;
    node.copyStats(stats);
    BOOST_CHECK_EQUAL(stats.cleanSubVer, "/Pinkcoin:s/b");
}

// A peers.dat too short to hold any addresses is refused: an empty file, and
// one that holds only the checksum of no data.
BOOST_AUTO_TEST_CASE(addrdb_read_short_file)
{
    boost::filesystem::path pathAddr = GetDataDir() / "peers.dat";
    BOOST_REQUIRE(!boost::filesystem::exists(pathAddr));

    std::vector<unsigned char> vchNone;
    uint256 hashNone = Hash(vchNone.begin(), vchNone.end());
    const std::vector<unsigned char> vchFiles[2] = {
        std::vector<unsigned char>(),
        std::vector<unsigned char>(hashNone.begin(), hashNone.end()),
    };
    for (int i = 0; i < 2; i++)
    {
        FILE* fp = fopen(pathAddr.string().c_str(), "wb");
        BOOST_REQUIRE(fp);
        BOOST_REQUIRE_EQUAL(fwrite(vchFiles[i].data(), 1, vchFiles[i].size(), fp), vchFiles[i].size());
        fclose(fp);

        CAddrMan addrman;
        BOOST_CHECK(!CAddrDB().Read(addrman));
        BOOST_CHECK_EQUAL(addrman.size(), 0);
    }
    boost::filesystem::remove(pathAddr);
}

BOOST_AUTO_TEST_SUITE_END()
