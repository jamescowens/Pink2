#include <boost/test/unit_test.hpp>

#include "main.h"
#include "net.h"
#include "util.h"

static CInv TxInv(unsigned int n)
{
    uint256 hash;
    hash = n + 1;
    return CInv(MSG_TX, hash);
}

static CInv BlockInv(unsigned int n)
{
    uint256 hash;
    hash = n + 1000000000;
    return CInv(MSG_BLOCK, hash);
}

// An address built without a name lookup.
static CAddress TestAddress(unsigned int n)
{
    struct in_addr ip;
    ip.s_addr = htonl(0x0b000000 | (n & 0xffffff)); // 11.x.y.z
    return CAddress(CService(ip, 9134));
}

BOOST_AUTO_TEST_SUITE(askfor_tests)

BOOST_AUTO_TEST_CASE(askfor_one_entry_per_item)
{
    CNode node(INVALID_SOCKET, CAddress(CService("10.0.3.1", 9134)), "", true);
    CInv inv = TxInv(7);
    node.AskFor(inv);
    node.AskFor(inv);
    node.AskFor(inv);
    BOOST_CHECK_EQUAL(node.mapAskFor.size(), 1U);
    BOOST_CHECK_EQUAL(mapAlreadyAskedFor.count(inv), 1U);
}

// A re-announced block is queued again: blocks are not deduplicated.
BOOST_AUTO_TEST_CASE(askfor_blocks_not_deduplicated)
{
    CNode node(INVALID_SOCKET, CAddress(CService("10.0.3.5", 9134)), "", true);
    CInv inv = BlockInv(7);
    node.AskFor(inv);
    node.AskFor(inv);
    BOOST_CHECK_EQUAL(node.mapAskFor.size(), 2U);
    BOOST_CHECK(node.setAskFor.empty());
}

BOOST_AUTO_TEST_CASE(askfor_bounded)
{
    CNode node(INVALID_SOCKET, CAddress(CService("10.0.3.2", 9134)), "", true);
    for (unsigned int i = 0; i < MAX_INV_SZ + 100; i++)
        node.AskFor(TxInv(i));
    BOOST_CHECK_EQUAL(node.mapAskFor.size(), MAX_INV_SZ + 1);
    BOOST_CHECK_EQUAL(mapAlreadyAskedFor.size(), MAX_INV_SZ);

    // Across peers, the shared map stays bounded too.
    CNode node2(INVALID_SOCKET, CAddress(CService("10.0.3.3", 9134)), "", true);
    for (unsigned int i = 0; i < 1000; i++)
        node2.AskFor(TxInv(MAX_INV_SZ + 1000 + i));
    BOOST_CHECK_EQUAL(mapAlreadyAskedFor.size(), MAX_INV_SZ);
}

BOOST_AUTO_TEST_CASE(send_queues_bounded)
{
    CNode node(INVALID_SOCKET, CAddress(CService("10.0.3.4", 9134)), "", true);
    for (unsigned int i = 0; i < 5000; i++)
        node.PushAddress(TestAddress(i + 1));
    BOOST_CHECK_EQUAL(node.vAddrToSend.size(), 1000U);

    for (unsigned int i = 0; i < MAX_INV_SZ + 100; i++)
        node.PushInventory(TxInv(i));
    BOOST_CHECK_EQUAL(node.vInventoryToSend.size(), MAX_INV_SZ);
    // A block is still queued when the queue is full.
    node.PushInventory(BlockInv(1));
    BOOST_CHECK_EQUAL(node.vInventoryToSend.size(), MAX_INV_SZ + 1);
    BOOST_CHECK(node.vInventoryToSend.back().type == MSG_BLOCK && node.vInventoryToSend.back().hash == BlockInv(1).hash);
}

BOOST_AUTO_TEST_SUITE_END()
