// Tests for how received transactions are handled before relay.
#include <boost/test/unit_test.hpp>

#include "main.h"
#include "net.h"

namespace {

void ReceiveAndProcess(CNode& node, const char* pszCommand, const CDataStream& ssPayload)
{
    CDataStream ssMsg(SER_NETWORK, PROTOCOL_VERSION);
    CMessageHeader hdr(pszCommand, ssPayload.size());
    uint256 hash = Hash(ssPayload.begin(), ssPayload.end());
    memcpy(&hdr.nChecksum, &hash, sizeof(hdr.nChecksum));
    ssMsg << hdr;
    ssMsg.write(&ssPayload[0], ssPayload.size());
    std::string strMsg = ssMsg.str();
    BOOST_REQUIRE(node.ReceiveMsgBytes(strMsg.data(), strMsg.size()));
    ProcessMessages(&node);
}

} // namespace

BOOST_AUTO_TEST_SUITE(txrelay_tests)

BOOST_AUTO_TEST_CASE(recent_rejects_last_until_the_next_best_block)
{
    LOCK(cs_main);
    uint256 hash = GetRandHash();
    BOOST_CHECK(!IsRecentlyRejectedTx(hash));
    AddRecentlyRejectedTx(hash);
    BOOST_CHECK(IsRecentlyRejectedTx(hash));

    uint256 hashBestChainSaved = hashBestChain;
    hashBestChain = GetRandHash();
    BOOST_CHECK(!IsRecentlyRejectedTx(hash));
    hashBestChain = hashBestChainSaved;
    BOOST_CHECK(!IsRecentlyRejectedTx(hash));
}

BOOST_AUTO_TEST_CASE(refused_transaction_not_requested_again)
{
    CNode node(INVALID_SOCKET, CAddress(CService("10.0.2.1", 9134)), "", true);
    node.nVersion = PROTOCOL_VERSION;
    node.SetRecvVersion(PROTOCOL_VERSION);
    node.fSuccessfullyConnected = true;

    // A transaction the pool refuses by policy: a nonstandard output.
    CTransaction tx;
    tx.vin.resize(1);
    tx.vin[0].prevout = COutPoint(GetRandHash(), 0);
    tx.vin[0].scriptSig = CScript() << std::vector<unsigned char>(72, 1);
    tx.vout.resize(1);
    tx.vout[0].nValue = COIN;
    tx.vout[0].scriptPubKey = CScript() << OP_TRUE;
    CDataStream ssTx(SER_NETWORK, PROTOCOL_VERSION);
    ssTx << tx;
    ReceiveAndProcess(node, "tx", ssTx);

    // Announced again, it is not asked for.
    std::vector<CInv> vInv(1, CInv(MSG_TX, tx.GetHash()));
    CDataStream ssInv(SER_NETWORK, PROTOCOL_VERSION);
    ssInv << vInv;
    ReceiveAndProcess(node, "inv", ssInv);
    BOOST_CHECK(node.mapAskFor.empty());
}

BOOST_AUTO_TEST_SUITE_END()
