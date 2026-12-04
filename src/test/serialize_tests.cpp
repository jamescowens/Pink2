#include <boost/test/unit_test.hpp>

#include <string>
#include <vector>

#include "serialize.h"

using namespace std;

BOOST_AUTO_TEST_SUITE(serialize_tests)

BOOST_AUTO_TEST_CASE(varints)
{
    // encode

    CDataStream ss(SER_DISK, 0);
    CDataStream::size_type size = 0;
    for (int i = 0; i < 100000; i++) {
        ss << VARINT(i);
        size += ::GetSerializeSize(VARINT(i), 0, 0);
        BOOST_CHECK(size == ss.size());
    }

    for (uint64_t i = 0;  i < 100000000000ULL; i += 999999937) {
        ss << VARINT(i);
        size += ::GetSerializeSize(VARINT(i), 0, 0);
        BOOST_CHECK(size == ss.size());
    }

    // decode
    for (int i = 0; i < 100000; i++) {
        int j;
        ss >> VARINT(j);
        BOOST_CHECK_MESSAGE(i == j, "decoded:" << j << " expected:" << i);
    }

    for (uint64_t i = 0;  i < 100000000000ULL; i += 999999937) {
        uint64_t j;
        ss >> VARINT(j);
        BOOST_CHECK_MESSAGE(i == j, "decoded:" << j << " expected:" << i);
    }

}

// A stream built from a byte vector holds exactly those bytes, none for an empty one.
BOOST_AUTO_TEST_CASE(datastream_from_byte_vector)
{
    CDataStream ssEmpty(vector<unsigned char>(), SER_DISK, 0);
    BOOST_CHECK(ssEmpty.empty());

    const unsigned char bytes[] = {0x00, 0x7f, 0x80, 0xff};
    CDataStream ss(vector<unsigned char>(bytes, bytes + sizeof(bytes)), SER_DISK, 0);
    BOOST_REQUIRE_EQUAL(ss.size(), sizeof(bytes));
    for (unsigned int i = 0; i < sizeof(bytes); i++)
        BOOST_CHECK_EQUAL((unsigned char)ss[i], bytes[i]);
}

BOOST_AUTO_TEST_SUITE_END()
