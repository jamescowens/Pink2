// Copyright (c) 2012-2014 The Bitcoin Core developers
// Copyright (c) 2026 The Pinkcoin developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <boost/test/unit_test.hpp>

#include "limitedmap.h"

BOOST_AUTO_TEST_SUITE(limitedmap_tests)

BOOST_AUTO_TEST_CASE(limitedmap_keeps_highest_values)
{
    limitedmap<int, int> map(10);
    BOOST_CHECK_EQUAL(map.max_size(), 10U);
    BOOST_CHECK(map.empty());

    for (int i = 0; i < 10; i++)
    {
        map.insert(std::make_pair(i, i + 1));
        BOOST_CHECK_EQUAL(map.size(), (size_t)(i + 1));
        BOOST_CHECK_EQUAL(map.count(i), 1U);
        BOOST_CHECK(map.find(i) != map.end());
        BOOST_CHECK_EQUAL(map.find(i)->second, i + 1);
    }

    // Inserting an existing key changes nothing.
    map.insert(std::make_pair(3, 100));
    BOOST_CHECK_EQUAL(map.size(), 10U);
    BOOST_CHECK_EQUAL(map.find(3)->second, 4);

    // A new key beyond the limit evicts the lowest value.
    map.insert(std::make_pair(-1, 50));
    BOOST_CHECK_EQUAL(map.size(), 10U);
    BOOST_CHECK_EQUAL(map.count(0), 0U);
    BOOST_CHECK_EQUAL(map.count(-1), 1U);

    // update() moves an entry's value; the lowest then goes first.
    map.update(map.find(1), 1000);
    BOOST_CHECK_EQUAL(map.find(1)->second, 1000);
    map.insert(std::make_pair(20, 60));
    BOOST_CHECK_EQUAL(map.count(1), 1U);
    BOOST_CHECK_EQUAL(map.count(2), 0U);

    map.erase(5);
    BOOST_CHECK_EQUAL(map.size(), 9U);
    BOOST_CHECK_EQUAL(map.count(5), 0U);
    map.erase(12345); // absent: no effect
    BOOST_CHECK_EQUAL(map.size(), 9U);

    // Shrinking evicts the lowest values.
    map.max_size(3);
    BOOST_CHECK_EQUAL(map.size(), 3U);
    BOOST_CHECK_EQUAL(map.count(1), 1U);  // 1000
    BOOST_CHECK_EQUAL(map.count(20), 1U); // 60
    BOOST_CHECK_EQUAL(map.count(-1), 1U); // 50
}

BOOST_AUTO_TEST_SUITE_END()
