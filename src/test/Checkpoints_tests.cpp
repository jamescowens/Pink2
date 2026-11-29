//
// Unit tests for block-chain checkpoints
//
#include <boost/assign/list_of.hpp> // for 'map_list_of()'
#include <boost/test/unit_test.hpp>
#include <boost/foreach.hpp>

#include "../checkpoints.h"
#include "../main.h"
#include "../util.h"

using namespace std;

BOOST_AUTO_TEST_SUITE(Checkpoints_tests)

BOOST_AUTO_TEST_CASE(sanity)
{
    uint256 p50000 = uint256("0x000000000f794eac0e68cbd44f803cf6efb5eb31ce88444f9dd5b9f183c71b47");
    uint256 p150000 = uint256("0x00000000016f84533d463b761dc14eb2efcc2f79ef6e799930da0880bd86bdaa");
    BOOST_CHECK(Checkpoints::CheckHardened(50000, p50000));
    BOOST_CHECK(Checkpoints::CheckHardened(150000, p150000));

    
    // Wrong hashes at checkpoints should fail:
    BOOST_CHECK(!Checkpoints::CheckHardened(50000, p150000));
    BOOST_CHECK(!Checkpoints::CheckHardened(150000, p50000));

    // ... but any hash not at a checkpoint should succeed:
    BOOST_CHECK(Checkpoints::CheckHardened(50000+1, p150000));
    BOOST_CHECK(Checkpoints::CheckHardened(150000+1, p50000));

    BOOST_CHECK(Checkpoints::GetTotalBlocksEstimate() >= 150000);
}    

// A -checkpoint entry refuses any other block at its height, and does nothing
// else: this test checks the other checkpoint functions with and without the
// entry.
BOOST_AUTO_TEST_CASE(configured_checkpoint_is_only_enforced_at_its_height)
{
    const int nEstimate = Checkpoints::GetTotalBlocksEstimate();
    const uint256 hash("0x1111111111111111111111111111111111111111111111111111111111111111");
    const uint256 hashOther("0x2222222222222222222222222222222222222222222222222222222222222222");
    const int nHeight = 900000000;

    mapArgs["-checkpoint"] = strprintf("%d,%s", nHeight, hash.GetHex().c_str());
    mapMultiArgs["-checkpoint"].push_back(mapArgs["-checkpoint"]);
    Checkpoints::GetCheckpointsFromConfig();
    mapArgs.erase("-checkpoint");
    mapMultiArgs.erase("-checkpoint");

    BOOST_CHECK(Checkpoints::CheckHardened(nHeight, hash));
    BOOST_CHECK(!Checkpoints::CheckHardened(nHeight, hashOther));
    BOOST_CHECK(Checkpoints::CheckHardened(nHeight + 1, hashOther));

    BOOST_CHECK_EQUAL(Checkpoints::GetTotalBlocksEstimate(), nEstimate);
    CBlockIndex index;
    std::map<uint256, CBlockIndex*> mapIndex;
    mapIndex[hash] = &index;
    BOOST_CHECK(Checkpoints::GetLastCheckpoint(mapIndex) == NULL);
}

BOOST_AUTO_TEST_SUITE_END()
