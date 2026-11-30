#include <boost/test/unit_test.hpp>

#include "main.h"
#include "txdb.h"
#include "util.h"

// A standard-looking transaction spending an output nobody has seen.
static CTransaction OrphanTx()
{
    CTransaction tx;
    tx.nTime = GetAdjustedTime();
    tx.vin.resize(1);
    tx.vin[0].prevout = COutPoint(GetRandHash(), 0);
    tx.vin[0].scriptSig << std::vector<unsigned char>(72, 1) << std::vector<unsigned char>(33, 2);
    tx.vout.resize(1);
    tx.vout[0].nValue = COIN;
    tx.vout[0].scriptPubKey << OP_DUP << OP_HASH160 << std::vector<unsigned char>(20, 3) << OP_EQUALVERIFY << OP_CHECKSIG;
    return tx;
}

BOOST_AUTO_TEST_SUITE(mempool_accept_tests)

// The pool's answers don't depend on -debug, which only changes what is printed.
BOOST_AUTO_TEST_CASE(accept_results_same_with_and_without_debug)
{
    bool fDebugWas = fDebug;
    for (int nDebug = 0; nDebug < 2; nDebug++)
    {
        fDebug = (nDebug == 1);
        CTxDB txdb("r");

        CTransaction txOrphan = OrphanTx();
        bool fMissingInputs = false;
        BOOST_CHECK(!txOrphan.AcceptToMemoryPool(txdb, &fMissingInputs));
        BOOST_CHECK(fMissingInputs);

        CTransaction txNonstandard = OrphanTx();
        txNonstandard.vout[0].scriptPubKey = CScript() << OP_TRUE;
        fMissingInputs = false;
        BOOST_CHECK(!txNonstandard.AcceptToMemoryPool(txdb, &fMissingInputs));
        BOOST_CHECK(!fMissingInputs);

        MapPrevTx mapInputs;
        std::map<uint256, CTxIndex> mapUnused;
        bool fInvalid = false;
        BOOST_CHECK(!txOrphan.FetchInputs(txdb, mapUnused, false, false, mapInputs, fInvalid));
        BOOST_CHECK(!fInvalid);
    }
    fDebug = fDebugWas;
}

BOOST_AUTO_TEST_SUITE_END()
