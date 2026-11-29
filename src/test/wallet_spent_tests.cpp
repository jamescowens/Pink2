// Tests for how the wallet tracks which of its outputs are spent.
#include <boost/test/unit_test.hpp>
#include <boost/foreach.hpp>

#include "main.h"
#include "txdb.h"
#include "wallet.h"

extern CWallet* pwalletMain; // test_bitcoin.cpp

namespace {

// A key in the test wallet and transactions paying to it. Removes what it
// added from the wallet and the memory pool when it goes.
struct WalletSpends
{
    CScript scriptMine;
    std::vector<uint256> vAdded;

    WalletSpends()
    {
        CKey key;
        key.MakeNewKey(true);
        BOOST_REQUIRE(pwalletMain->AddKey(key));
        scriptMine.SetDestination(key.GetPubKey().GetID());
    }
    ~WalletSpends()
    {
        BOOST_FOREACH(const uint256& hash, vAdded)
            pwalletMain->EraseFromWallet(hash);
        LOCK(mempool.cs);
        mempool.clear();
    }
    // A transaction an hour old paying nValue to the wallet from prevout.
    CTransaction Pay(const COutPoint& prevout, int64_t nValue)
    {
        CTransaction tx;
        tx.nTime = GetAdjustedTime() - 3600;
        tx.vin.push_back(CTxIn(prevout));
        tx.vout.push_back(CTxOut(nValue, scriptMine));
        return tx;
    }
    // Adds tx to the wallet as received an hour ago; with fInBlock, as
    // confirmed in the genesis block, which is the test chain's tip.
    void Add(const CTransaction& tx, bool fInBlock)
    {
        CWalletTx wtx(pwalletMain, tx);
        if (fInBlock)
        {
            wtx.hashBlock = pindexGenesisBlock->GetBlockHash();
            wtx.nIndex = 0;
        }
        pwalletMain->AddToWallet(wtx);
        vAdded.push_back(tx.GetHash());
        CWalletTx& wtxIn = pwalletMain->mapWallet[tx.GetHash()];
        wtxIn.fMerkleVerified = fInBlock;
        wtxIn.nTimeReceived = wtxIn.nTimeSmart = GetAdjustedTime() - 3600;
    }
    void Pool(CTransaction tx)
    {
        LOCK(mempool.cs);
        mempool.addUnchecked(tx.GetHash(), tx);
    }
    bool InWallet(const CTransaction& tx) const
    {
        return pwalletMain->mapWallet.count(tx.GetHash()) != 0;
    }
    bool Spent(const CTransaction& tx, unsigned int n) const
    {
        std::map<uint256, CWalletTx>::const_iterator mi = pwalletMain->mapWallet.find(tx.GetHash());
        BOOST_REQUIRE(mi != pwalletMain->mapWallet.end());
        return mi->second.IsSpent(n);
    }
    void Repair()
    {
        int nMismatch = 0, nOrphans = 0;
        int64_t nBalance = 0;
        pwalletMain->FixSpentCoins(nMismatch, nBalance, nOrphans, false);
    }
};

} // namespace

BOOST_AUTO_TEST_SUITE(wallet_spent_tests)

// A wallet transaction confirms while a pooled wallet transaction spends its
// output: the output stays spent, so the wallet does not offer it again.
BOOST_AUTO_TEST_CASE(output_spent_by_a_pooled_transaction_stays_spent_on_confirmation)
{
    LOCK(cs_main);
    WalletSpends w;
    CTransaction a = w.Pay(COutPoint(GetRandHash(), 0), 10 * COIN);
    CTransaction b = w.Pay(COutPoint(a.GetHash(), 0), 9 * COIN);
    w.Add(a, false);
    w.Add(b, false);
    w.Pool(b);
    BOOST_REQUIRE(w.Spent(a, 0));

    w.Add(a, true);
    BOOST_CHECK(w.Spent(a, 0));
}

// The same with no pooled spender: confirmation marks the output unspent,
// as before.
BOOST_AUTO_TEST_CASE(output_with_no_pooled_spender_is_unspent_on_confirmation)
{
    LOCK(cs_main);
    WalletSpends w;
    CTransaction a = w.Pay(COutPoint(GetRandHash(), 0), 10 * COIN);
    CTransaction b = w.Pay(COutPoint(a.GetHash(), 0), 9 * COIN);
    w.Add(a, false);
    w.Add(b, false);
    BOOST_REQUIRE(w.Spent(a, 0));

    w.Add(a, true);
    BOOST_CHECK(!w.Spent(a, 0));
}

// repairwallet keeps a wallet transaction that is in the memory pool, however
// long it has waited, and the output it spends stays spent, although the
// chain's index shows that output unspent.
BOOST_AUTO_TEST_CASE(repair_keeps_pooled_transactions_and_what_they_spend)
{
    LOCK(cs_main);
    WalletSpends w;
    CTxDB txdb;
    CTransaction a = w.Pay(COutPoint(GetRandHash(), 0), 10 * COIN);
    CTransaction b = w.Pay(COutPoint(a.GetHash(), 0), 9 * COIN);
    BOOST_REQUIRE(txdb.AddTxIndex(a, CDiskTxPos(1, 0, 0), 1));
    w.Add(a, true);
    w.Add(b, false);
    w.Pool(b);
    BOOST_REQUIRE(w.Spent(a, 0));

    w.Repair();
    BOOST_CHECK(w.InWallet(b));
    BOOST_CHECK(w.InWallet(a));
    if (w.InWallet(a))
        BOOST_CHECK(w.Spent(a, 0));
    txdb.EraseTxIndex(a);
}

// repairwallet removes a wallet transaction the network never took: not
// confirmed, not in the memory pool, and more than ten minutes old; it
// keeps the others.
BOOST_AUTO_TEST_CASE(repair_removes_transactions_the_network_never_took)
{
    LOCK(cs_main);
    WalletSpends w;
    CTransaction x = w.Pay(COutPoint(GetRandHash(), 0), COIN);
    w.Add(x, false);
    BOOST_REQUIRE(w.InWallet(x));

    w.Repair();
    BOOST_CHECK(!w.InWallet(x));
}

BOOST_AUTO_TEST_SUITE_END()
