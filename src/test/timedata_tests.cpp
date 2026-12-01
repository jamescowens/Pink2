#include <boost/test/unit_test.hpp>

#include <limits>
#include <string>

#include "netbase.h"
#include "util.h"

// AddTimeData keeps its state in process-wide statics (the last 200 samples,
// the peers already counted, and the warning's one-shot latch), so this is one
// test case, in order. Other suites' version messages also add samples, so
// each step below adds 200 new peers, which replaces every earlier sample.

BOOST_AUTO_TEST_SUITE(timedata_tests)

static const int64_t nNow = 1764547200; // 2025-12-01 00:00:00 UTC
static const int nSamples = 200;        // samples AddTimeData keeps

static void AddPeerAt(int nPeer, int64_t nTime)
{
    CNetAddr addr(strprintf("10.99.%d.%d", nPeer / 256, nPeer % 256));
    AddTimeData(addr, nTime, false);
}

static void AddPeer(int nPeer, int64_t nOffset)
{
    AddPeerAt(nPeer, nNow + nOffset);
}

BOOST_AUTO_TEST_CASE(clock_warning_without_synctime)
{
    std::string strMiscWarningSaved = strMiscWarning;
    strMiscWarning = "";
    SetMockTime(nNow);

    // Our clock is right and the median peer offset is 0: no warning.
    AddPeer(1, -56);
    for (int nPeer = 2; nPeer <= nSamples; nPeer++)
        AddPeer(nPeer, 0);
    BOOST_CHECK_EQUAL(strMiscWarning, "");

    // Now every peer says our clock is 2 minutes slow: the warning is right.
    for (int nPeer = nSamples + 1; nPeer <= 2 * nSamples; nPeer++)
        AddPeer(nPeer, 120);
    BOOST_CHECK(strMiscWarning.find("date and time are correct") != std::string::npos);

    // Timestamps at the ends of the int64_t range must not overflow the offset
    // or median arithmetic. A -fsanitize=undefined build checks this step.
    for (int nPeer = 2 * nSamples + 1; nPeer <= 3 * nSamples; nPeer++)
        AddPeerAt(nPeer, std::numeric_limits<int64_t>::max());
    for (int nPeer = 3 * nSamples + 1; nPeer <= 4 * nSamples; nPeer++)
        AddPeerAt(nPeer, std::numeric_limits<int64_t>::min());

    SetMockTime(0);
    strMiscWarning = strMiscWarningSaved;
}

BOOST_AUTO_TEST_SUITE_END()
