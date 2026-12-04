#include <boost/test/unit_test.hpp>

#include <stdexcept>
#include <string>

#include "bitcoinrpc.h"
#include "key.h"
#include "util.h"

using namespace json_spirit;

BOOST_AUTO_TEST_SUITE(rpcwallet_tests)

// A multisignature script names at most 16 keys.
BOOST_AUTO_TEST_CASE(addmultisigaddress_at_most_16_keys)
{
    Array keys;
    for (int i = 0; i < 17; i++)
    {
        CKey key;
        key.MakeNewKey(true);
        keys.push_back(HexStr(key.GetPubKey().Raw()));
    }
    Array params;
    params.push_back(1);
    params.push_back(keys);
    BOOST_CHECK_THROW(addmultisigaddress(params, false), std::runtime_error);
}

static bool ScriptTooLarge(const std::runtime_error& e)
{
    return std::string(e.what()).find("redeemScript is too large") != std::string::npos;
}

// Sixteen compressed keys make a script over the 520-byte limit for one, and
// the error says so.
BOOST_AUTO_TEST_CASE(addmultisigaddress_script_size_limit)
{
    Array keys;
    for (int i = 0; i < 16; i++)
    {
        CKey key;
        key.MakeNewKey(true);
        keys.push_back(HexStr(key.GetPubKey().Raw()));
    }
    Array params;
    params.push_back(1);
    params.push_back(keys);
    BOOST_CHECK_EXCEPTION(addmultisigaddress(params, false), std::runtime_error, ScriptTooLarge);
}

BOOST_AUTO_TEST_SUITE_END()
