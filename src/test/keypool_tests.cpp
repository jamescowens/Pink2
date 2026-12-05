#include <boost/test/unit_test.hpp>

#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "main.h"
#include "wallet.h"
#include "walletdb.h"

// The wallet when its key pool cannot give it a key.

// A wallet whose keys are stored encrypted and which holds no master key.
class LockedWallet : public CWallet
{
public:
    LockedWallet() { SetCrypted(); }
};

BOOST_AUTO_TEST_SUITE(keypool_tests)

// A send that needs change fails when there is no key for the change.
BOOST_AUTO_TEST_CASE(create_transaction_without_change_key)
{
    LockedWallet wallet;
    BOOST_REQUIRE(wallet.IsLocked());

    CKey key;
    key.MakeNewKey(true);
    CPubKey pubkey = key.GetPubKey();
    BOOST_REQUIRE(wallet.AddCryptedKey(pubkey, std::vector<unsigned char>(48, 0x01)));

    // A confirmed coin of 10 PINK to the wallet's key, placed in the genesis block.
    CTransaction tx;
    tx.nTime = GetAdjustedTime() - 3600;
    tx.vin.resize(1);
    tx.vin[0].prevout = COutPoint(uint256(1), 0);
    tx.vout.resize(1);
    tx.vout[0].nValue = 10 * COIN;
    tx.vout[0].scriptPubKey.SetDestination(pubkey.GetID());
    CWalletTx wtx(&wallet, tx);
    wtx.hashBlock = hashGenesisBlock;
    wtx.nIndex = 0;
    wtx.fMerkleVerified = true;
    {
        LOCK(wallet.cs_wallet);
        wallet.mapWallet[wtx.GetHash()] = wtx;
    }
    std::vector<COutput> vCoins;
    wallet.AvailableCoins(vCoins, true);
    BOOST_REQUIRE_EQUAL(vCoins.size(), 1U);

    // Sending 1 PINK leaves change, and the key pool is empty.
    CKey keyTo;
    keyTo.MakeNewKey(true);
    CScript scriptTo;
    scriptTo.SetDestination(keyTo.GetPubKey().GetID());
    std::vector<std::pair<CScript, int64_t> > vecSend;
    vecSend.push_back(std::make_pair(scriptTo, 1 * COIN));

    CWalletTx wtxNew;
    CReserveKey reservekey(&wallet);
    int64_t nFee = 0;
    int32_t nChangePos = -1;
    BOOST_CHECK(!wallet.CreateTransaction(vecSend, wtxNew, reservekey, nFee, nChangePos, 1));
    BOOST_CHECK(wtxNew.vin.empty());
}

static bool InvalidPoolKey(const std::runtime_error& e)
{
    return std::string(e.what()).find("invalid key in key pool") != std::string::npos;
}

// Listing the key pool's keys reports a pool record whose key is not a valid
// public key.
BOOST_AUTO_TEST_CASE(reserve_keys_with_invalid_pool_key)
{
    CWallet wallet("keypool_tests.dat");

    // A pool record with a key the wallet holds is listed.
    CKey key;
    key.MakeNewKey(true);
    BOOST_REQUIRE(wallet.CCryptoKeyStore::AddKey(key));
    BOOST_REQUIRE(CWalletDB(wallet.strWalletFile, "cr+").WritePool(2, CKeyPool(key.GetPubKey())));
    {
        LOCK(wallet.cs_wallet);
        wallet.setKeyPool.insert(2);
    }
    std::set<CKeyID> setAddress;
    BOOST_CHECK_NO_THROW(wallet.GetAllReserveKeys(setAddress));
    BOOST_CHECK_EQUAL(setAddress.size(), 1U);
    BOOST_CHECK(setAddress.count(key.GetPubKey().GetID()));

    // A pool record whose public key is not valid.
    BOOST_REQUIRE(CWalletDB(wallet.strWalletFile).WritePool(1, CKeyPool(CPubKey(std::vector<unsigned char>(5, 0x02)))));
    {
        LOCK(wallet.cs_wallet);
        wallet.setKeyPool.insert(1);
    }
    BOOST_CHECK_EXCEPTION(wallet.GetAllReserveKeys(setAddress), std::runtime_error, InvalidPoolKey);
    BOOST_CHECK(setAddress.empty());
}

BOOST_AUTO_TEST_SUITE_END()
