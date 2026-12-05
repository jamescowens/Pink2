#include <boost/test/unit_test.hpp>

#include <cstring>

#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/obj_mac.h>

#include "key.h"
#include "stealth.h"

// Spend keys derived for stealth payments: a key is 32 bytes, and a key whose
// top bytes are zero is a key like any other.

static ec_secret SecretFromByte(uint8_t n)
{
    ec_secret s;
    memset(s.e, 0, ec_secret_size);
    s.e[ec_secret_size - 1] = n;
    return s;
}

static bool SameSecret(const ec_secret& a, const ec_secret& b)
{
    return memcmp(a.e, b.e, ec_secret_size) == 0;
}

// (2 - a) mod n, n the order of the secp256k1 group.
static ec_secret TwoMinus(const ec_secret& a)
{
    BN_CTX* ctx = BN_CTX_new();
    EC_GROUP* group = EC_GROUP_new_by_curve_name(NID_secp256k1);
    BIGNUM* order = BN_new();
    BIGNUM* bnA = BN_bin2bn(a.e, ec_secret_size, nullptr);
    BIGNUM* two = BN_new();
    BIGNUM* r = BN_new();
    BOOST_REQUIRE(ctx && group && order && bnA && two && r);
    BOOST_REQUIRE(EC_GROUP_get_order(group, order, ctx));
    BOOST_REQUIRE(BN_set_word(two, 2));
    BOOST_REQUIRE(BN_mod_sub(r, two, bnA, order, ctx));

    ec_secret out;
    memset(out.e, 0, ec_secret_size);
    int nBytes = BN_num_bytes(r);
    BOOST_REQUIRE(nBytes > 0 && nBytes <= (int) ec_secret_size);
    BOOST_REQUIRE_EQUAL(BN_bn2bin(r, out.e + ec_secret_size - nBytes), nBytes);

    BN_free(r);
    BN_free(two);
    BN_free(bnA);
    BN_free(order);
    EC_GROUP_free(group);
    BN_CTX_free(ctx);
    return out;
}

BOOST_AUTO_TEST_SUITE(stealth_tests)

// 1 + 1 is the key 2: 31 zero bytes, then 0x02.
BOOST_AUTO_TEST_CASE(shared_to_secret_spend_small_key)
{
    ec_secret sharedS = SecretFromByte(1);
    ec_secret spendSecret = SecretFromByte(1);
    ec_secret secretOut;
    BOOST_REQUIRE_EQUAL(StealthSharedToSecretSpend(sharedS, spendSecret, secretOut), 0);
    BOOST_CHECK(SameSecret(secretOut, SecretFromByte(2)));
}

// The key the receiver derives pays to the one-time key the sender derived.
// The first payment uses random keys; the second uses a spend key chosen so
// that the derived key is 2.
BOOST_AUTO_TEST_CASE(secret_spend_matches_payment_key)
{
    ec_secret scanSecret, ephemSecret, spendSecret;
    BOOST_REQUIRE_EQUAL(GenerateRandomSecret(scanSecret), 0);
    BOOST_REQUIRE_EQUAL(GenerateRandomSecret(ephemSecret), 0);
    BOOST_REQUIRE_EQUAL(GenerateRandomSecret(spendSecret), 0);

    ec_point scanPubkey, ephemPubkey, spendPubkey;
    BOOST_REQUIRE_EQUAL(SecretToPublicKey(scanSecret, scanPubkey), 0);
    BOOST_REQUIRE_EQUAL(SecretToPublicKey(ephemSecret, ephemPubkey), 0);
    BOOST_REQUIRE_EQUAL(SecretToPublicKey(spendSecret, spendPubkey), 0);

    for (int nPayment = 0; nPayment < 2; nPayment++)
    {
        ec_secret sharedS;
        ec_point pkOut;
        BOOST_REQUIRE_EQUAL(StealthSecret(ephemSecret, scanPubkey, spendPubkey, sharedS, pkOut), 0);

        if (nPayment == 1)
        {
            // The shared secret depends on the scan and ephemeral keys only.
            spendSecret = TwoMinus(sharedS);
            BOOST_REQUIRE_EQUAL(SecretToPublicKey(spendSecret, spendPubkey), 0);
            BOOST_REQUIRE_EQUAL(StealthSecret(ephemSecret, scanPubkey, spendPubkey, sharedS, pkOut), 0);
        }

        ec_secret secretOut;
        BOOST_REQUIRE_EQUAL(StealthSecretSpend(scanSecret, ephemPubkey, spendSecret, secretOut), 0);
        if (nPayment == 1)
            BOOST_CHECK(SameSecret(secretOut, SecretFromByte(2)));

        ec_point outPubkey;
        BOOST_REQUIRE_EQUAL(SecretToPublicKey(secretOut, outPubkey), 0);
        BOOST_CHECK(outPubkey == pkOut);

        // The wallet makes its key from the same 32 bytes.
        CSecret vchSecret(secretOut.e, secretOut.e + ec_secret_size);
        CKey key;
        BOOST_REQUIRE(key.SetSecret(vchSecret, true));
        BOOST_CHECK(key.GetPubKey() == CPubKey(pkOut));
    }
}

BOOST_AUTO_TEST_SUITE_END()
