#include <boost/test/unit_test.hpp>

#include <openssl/rand.h>

#include <vector>

#include "key.h"
#include "keystore.h"
#include "script.h"

// Exposes the protected encrypt and unlock steps that CWallet drives.
class TestCryptoKeyStore : public CCryptoKeyStore
{
public:
    bool EncryptWith(CKeyingMaterial& vMasterKeyIn) { return EncryptKeys(vMasterKeyIn); }
    bool UnlockWith(const CKeyingMaterial& vMasterKeyIn) { return Unlock(vMasterKeyIn); }
};

static CKeyingMaterial NewMasterKey()
{
    CKeyingMaterial vMasterKey(WALLET_CRYPTO_KEY_SIZE);
    BOOST_REQUIRE(RAND_bytes(&vMasterKey[0], WALLET_CRYPTO_KEY_SIZE) == 1);
    return vMasterKey;
}

BOOST_AUTO_TEST_SUITE(keystore_tests)

// Unlock checks the master key against a key that has a stored secret.
BOOST_AUTO_TEST_CASE(unlock_checks_key_with_stored_secret)
{
    TestCryptoKeyStore store;
    CKey key;
    key.MakeNewKey(true);
    BOOST_REQUIRE(store.AddKey(key));
    CKeyingMaterial vMasterKey = NewMasterKey();
    BOOST_REQUIRE(store.EncryptWith(vMasterKey));
    BOOST_REQUIRE(store.LockKeyStore());

    CKey keyOther;
    keyOther.MakeNewKey(true);
    BOOST_REQUIRE(store.AddCryptedKey(keyOther.GetPubKey(), std::vector<unsigned char>()));

    BOOST_CHECK(!store.UnlockWith(NewMasterKey()));
    BOOST_CHECK(store.IsLocked());
    BOOST_REQUIRE(store.UnlockWith(vMasterKey));
    BOOST_CHECK(!store.IsLocked());

    CKey keyOut;
    BOOST_REQUIRE(store.GetKey(key.GetPubKey().GetID(), keyOut));
    BOOST_CHECK(keyOut.GetPubKey() == key.GetPubKey());
    BOOST_CHECK(!store.GetKey(keyOther.GetPubKey().GetID(), keyOut));
}

BOOST_AUTO_TEST_SUITE_END()
