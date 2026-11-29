#include <boost/test/unit_test.hpp>

#include <vector>

#include "net.h"
#include "util.h"

// Add n inbound peers from addr to vNodes, as ThreadSocketHandler does.
static void AddInbound(std::vector<CNode*>& vAdded, const CNetAddr& addr, int n)
{
    for (int i = 0; i < n; i++)
    {
        CNode* pnode = new CNode(INVALID_SOCKET, CAddress(CService(addr, 20000 + i)), "", true);
        vAdded.push_back(pnode);
        LOCK(cs_vNodes);
        vNodes.push_back(pnode);
    }
}

static void RemoveAll(std::vector<CNode*>& vAdded)
{
    {
        LOCK(cs_vNodes);
        BOOST_FOREACH(CNode* pnode, vAdded)
            vNodes.erase(std::remove(vNodes.begin(), vNodes.end(), pnode), vNodes.end());
    }
    BOOST_FOREACH(CNode* pnode, vAdded)
        delete pnode;
    vAdded.clear();
}

BOOST_AUTO_TEST_SUITE(inbound_tests)

BOOST_AUTO_TEST_CASE(inbound_per_address_limit)
{
    std::vector<CNode*> vAdded;
    CNetAddr addrA("11.1.2.3"), addrB("11.1.2.4"), addrLocal("127.0.0.1");

    BOOST_CHECK(InboundFromAddressAllowed(addrA));
    AddInbound(vAdded, addrA, MAX_INBOUND_PER_ADDRESS - 1);
    BOOST_CHECK(InboundFromAddressAllowed(addrA));
    AddInbound(vAdded, addrA, 1);
    BOOST_CHECK(!InboundFromAddressAllowed(addrA));
    // Another address is counted on its own.
    BOOST_CHECK(InboundFromAddressAllowed(addrB));
    // Loopback (an onion service's inbound connections) is not limited.
    AddInbound(vAdded, addrLocal, MAX_INBOUND_PER_ADDRESS + 3);
    BOOST_CHECK(InboundFromAddressAllowed(addrLocal));

    RemoveAll(vAdded);
    BOOST_CHECK(InboundFromAddressAllowed(addrA));
}

BOOST_AUTO_TEST_SUITE_END()
