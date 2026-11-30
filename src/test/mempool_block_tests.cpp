// Tests for how the memory pool follows a newly connected block.
#include <boost/test/unit_test.hpp>

#include "main.h"
#include "txdb.h"

namespace {

CTransaction SpendTx(const COutPoint& prevout, int64_t nValue = COIN)
{
    CTransaction tx;
    tx.vin.resize(1);
    tx.vin[0].prevout = prevout;
    tx.vout.resize(1);
    tx.vout[0].nValue = nValue;
    tx.vout[0].scriptPubKey = CScript() << OP_TRUE;
    return tx;
}

} // namespace

BOOST_AUTO_TEST_SUITE(mempool_block_tests)

BOOST_AUTO_TEST_CASE(block_takes_its_transactions_and_their_conflicts)
{
    LOCK2(cs_main, mempool.cs);
    mempool.clear();

    CTransaction a = SpendTx(COutPoint(GetRandHash(), 0));   // pooled
    CTransaction a2 = SpendTx(COutPoint(a.GetHash(), 0));    // pooled, spends a
    CTransaction c = SpendTx(COutPoint(GetRandHash(), 0));   // pooled, unrelated
    CTransaction d = SpendTx(COutPoint(GetRandHash(), 1));   // pooled and in the block
    CTransaction d2 = SpendTx(COutPoint(d.GetHash(), 0));    // pooled, spends d
    CTransaction b = SpendTx(a.vin[0].prevout, 2 * COIN);    // in the block, spends what a spends
    mempool.addUnchecked(a.GetHash(), a);
    mempool.addUnchecked(a2.GetHash(), a2);
    mempool.addUnchecked(c.GetHash(), c);
    mempool.addUnchecked(d.GetHash(), d);
    mempool.addUnchecked(d2.GetHash(), d2);
    BOOST_REQUIRE_EQUAL(mempool.size(), 5U);

    std::vector<CTransaction> vtx;
    vtx.push_back(d);
    vtx.push_back(b);
    mempool.removeForBlock(vtx);

    BOOST_CHECK(!mempool.exists(d.GetHash()));   // in the block
    BOOST_CHECK(!mempool.exists(a.GetHash()));   // spends what the block spends
    BOOST_CHECK(!mempool.exists(a2.GetHash()));  // and what spends it
    BOOST_CHECK(mempool.exists(c.GetHash()));
    BOOST_CHECK(mempool.exists(d2.GetHash()));   // spends a confirmed transaction now
    BOOST_CHECK_EQUAL(mempool.size(), 2U);
    mempool.clear();
}

BOOST_AUTO_TEST_CASE(spenders_of_a_transaction_not_in_the_pool_leave_it)
{
    LOCK2(cs_main, mempool.cs);
    mempool.clear();
    CTxDB txdb;

    CTransaction t = SpendTx(COutPoint(GetRandHash(), 0));   // not pooled
    CTransaction c = SpendTx(COutPoint(t.GetHash(), 0));     // pooled, spends t
    CTransaction g = SpendTx(COutPoint(c.GetHash(), 0));     // pooled, spends c
    CTransaction u = SpendTx(COutPoint(GetRandHash(), 0));   // pooled, unrelated
    mempool.addUnchecked(c.GetHash(), c);
    mempool.addUnchecked(g.GetHash(), g);
    mempool.addUnchecked(u.GetHash(), u);

    mempool.removeSpendersOf(txdb, t);
    BOOST_CHECK(!mempool.exists(c.GetHash()));
    BOOST_CHECK(!mempool.exists(g.GetHash()));
    BOOST_CHECK(mempool.exists(u.GetHash()));

    // A transaction that is in the pool keeps its spenders.
    mempool.addUnchecked(t.GetHash(), t);
    mempool.addUnchecked(c.GetHash(), c);
    mempool.removeSpendersOf(txdb, t);
    BOOST_CHECK(mempool.exists(t.GetHash()));
    BOOST_CHECK(mempool.exists(c.GetHash()));
    mempool.clear();
}

// A transaction that is in the chain keeps its pooled spenders: after a
// reorganization, a transaction of the disconnected branch that the new
// branch also holds is not taken back into the pool, and what spends it is
// still valid.
BOOST_AUTO_TEST_CASE(spenders_of_a_transaction_in_the_chain_stay)
{
    LOCK2(cs_main, mempool.cs);
    mempool.clear();
    CTxDB txdb;

    CTransaction t = SpendTx(COutPoint(GetRandHash(), 0));   // in the chain, not pooled
    CTransaction c = SpendTx(COutPoint(t.GetHash(), 0));     // pooled, spends t
    BOOST_REQUIRE(txdb.AddTxIndex(t, CDiskTxPos(1, 0, 0), 1));
    BOOST_REQUIRE(txdb.ContainsTx(t.GetHash()));
    mempool.addUnchecked(c.GetHash(), c);

    mempool.removeSpendersOf(txdb, t);
    BOOST_CHECK(mempool.exists(c.GetHash()));

    txdb.EraseTxIndex(t);
    mempool.clear();
}

// A standard transaction of about nInputs * 530 bytes.
static CTransaction WideTx(unsigned int nInputs)
{
    CTransaction tx;
    for (unsigned int i = 0; i < nInputs; i++)
    {
        CTxIn txin(COutPoint(GetRandHash(), 0));
        txin.scriptSig = CScript() << std::vector<unsigned char>(490, 1);
        tx.vin.push_back(txin);
    }
    tx.vout.resize(1);
    tx.vout[0].nValue = COIN;
    tx.vout[0].scriptPubKey = CScript() << OP_DUP << OP_HASH160 << std::vector<unsigned char>(20, 7) << OP_EQUALVERIFY << OP_CHECKSIG;
    return tx;
}

BOOST_AUTO_TEST_CASE(pool_refuses_transactions_larger_than_standard)
{
    LOCK(cs_main);
    CTxDB txdb("r");

    CTransaction txFits = WideTx(450);
    BOOST_REQUIRE_LE(::GetSerializeSize(txFits, SER_NETWORK, PROTOCOL_VERSION), MAX_STANDARD_TX_SIZE);
    BOOST_REQUIRE(txFits.IsStandard());
    bool fMissingInputs = false;
    BOOST_CHECK(!mempool.accept(txdb, txFits, &fMissingInputs));
    BOOST_CHECK(fMissingInputs); // got as far as its inputs

    CTransaction txTooLarge = WideTx(480);
    BOOST_REQUIRE_GT(::GetSerializeSize(txTooLarge, SER_NETWORK, PROTOCOL_VERSION), MAX_STANDARD_TX_SIZE);
    BOOST_REQUIRE(txTooLarge.IsStandard());
    fMissingInputs = false;
    BOOST_CHECK(!mempool.accept(txdb, txTooLarge, &fMissingInputs));
    BOOST_CHECK(!fMissingInputs);
    BOOST_CHECK_EQUAL(txTooLarge.nDoS, 0);
}

BOOST_AUTO_TEST_CASE(spent_input_found_before_signatures)
{
    CTransaction txPrev = SpendTx(COutPoint(GetRandHash(), 0));
    txPrev.vout.resize(3);
    for (unsigned int i = 0; i < 3; i++)
        txPrev.vout[i] = txPrev.vout[0];
    MapPrevTx mapInputs;
    mapInputs[txPrev.GetHash()] = std::make_pair(CTxIndex(CDiskTxPos(1, 1, 1), 3), txPrev);

    CTransaction tx;
    tx.vin.push_back(CTxIn(COutPoint(txPrev.GetHash(), 0)));
    tx.vin.push_back(CTxIn(COutPoint(txPrev.GetHash(), 2)));
    tx.vout.resize(1);
    BOOST_CHECK(!AnyInputAlreadySpent(tx, mapInputs));

    // Output 2 spent on the chain.
    mapInputs[txPrev.GetHash()].first.vSpent[2] = CDiskTxPos(1, 2, 3);
    BOOST_CHECK(AnyInputAlreadySpent(tx, mapInputs));

    // An input out of range is left to ConnectInputs, which scores it.
    CTransaction txBad;
    txBad.vin.push_back(CTxIn(COutPoint(txPrev.GetHash(), 7)));
    BOOST_CHECK(!AnyInputAlreadySpent(txBad, mapInputs));
}

BOOST_AUTO_TEST_SUITE_END()
