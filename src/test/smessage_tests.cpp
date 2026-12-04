#include <boost/test/unit_test.hpp>
#include <boost/filesystem.hpp>
#include <boost/lexical_cast.hpp>

#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "main.h"
#include "net.h"
#include "smessage.h"
#include "util.h"

// Secure messaging's peer messages, driven through SecureMsgReceiveData as
// ProcessMessage does, from a node with no socket.

static int64_t BucketNow()
{
    int64_t now = GetAdjustedTime();
    return now - now % SMSG_BUCKET_LEN;
}

// A peer with no socket whose misbehavior score the tests can read.
class TestPeer : public CNode
{
public:
    TestPeer() : CNode(INVALID_SOCKET, CAddress(CService("10.66.0.1", 9134)), "", true) {}
    int Misbehavior() const { return nMisbehavior; }
};

static TestPeer* NewPeer()
{
    return new TestPeer();
}

static size_t QueuedMessages(CNode* pnode)
{
    LOCK(pnode->cs_vSend);
    return pnode->vSendMsg.size();
}

static bool Receive(CNode* pnode, const char* pszCommand, const std::vector<unsigned char>& vchData)
{
    CDataStream ss(SER_NETWORK, PROTOCOL_VERSION);
    ss << vchData;
    return SecureMsgReceiveData(pnode, pszCommand, ss);
}

template <typename T>
static void Append(std::vector<unsigned char>& v, const T& value)
{
    const unsigned char* p = (const unsigned char*)&value;
    v.insert(v.end(), p, p + sizeof(value));
}

// A message header with the given time and payload length.
static std::vector<unsigned char> Header(int64_t nTime, uint32_t nPayload)
{
    std::vector<unsigned char> vchHeader(SMSG_HDR_LEN, 0);
    SecureMessage* psmsg = (SecureMessage*)vchHeader.data();
    psmsg->version[0] = 1;
    psmsg->timestamp = nTime;
    psmsg->nPayload = nPayload;
    return vchHeader;
}

// The start of an smsgMsg bunch: message count and bucket time.
static std::vector<unsigned char> Bunch(uint32_t nMessages, int64_t nBucket)
{
    std::vector<unsigned char> vchData;
    Append(vchData, nMessages);
    Append(vchData, nBucket);
    return vchData;
}

BOOST_AUTO_TEST_SUITE(smessage_tests)

// The smallest payload a sender can build is one AES block.
BOOST_AUTO_TEST_CASE(smsg_payload_at_least_one_cipher_block)
{
    std::vector<unsigned char> vchHeader = Header(GetAdjustedTime(), 0);
    std::vector<unsigned char> vchPayload(16, 0x5a);
    for (uint32_t n = 0; n < 16; n++)
        BOOST_CHECK_EQUAL(SecureMsgValidate(vchHeader.data(), vchPayload.data(), n), 6);
    BOOST_CHECK(SecureMsgValidate(vchHeader.data(), vchPayload.data(), 16) != 6);
}

// Each message in a bunch is checked against the bytes received before it is used.
BOOST_AUTO_TEST_CASE(smsg_message_checked_against_data_received)
{
    int64_t nBucket = BucketNow();

    TestPeer* pnode = NewPeer();
    std::vector<unsigned char> vchLong = Bunch(1, nBucket);
    std::vector<unsigned char> vchHeader = Header(nBucket, SMSG_MAX_MSG_WORST + 1);
    vchLong.insert(vchLong.end(), vchHeader.begin(), vchHeader.end());
    vchLong.insert(vchLong.end(), 16, 0x5a);
    Receive(pnode, "smsgMsg", vchLong);
    BOOST_CHECK_EQUAL(pnode->Misbehavior(), 0);
    delete pnode;

    LOCK(cs_smsg);
    smsgBuckets.erase(nBucket);
}

// A bunch goes on after a message it refuses.
BOOST_AUTO_TEST_CASE(smsg_bunch_goes_on_after_refused_message)
{
    int64_t nNow = GetAdjustedTime();
    int64_t nBucket = nNow - nNow % SMSG_BUCKET_LEN;

    // A whole message, with its proof of work.
    std::vector<unsigned char> vchGood = Header(nNow, 32);
    std::vector<unsigned char> vchGoodPayload(32);
    for (unsigned int i = 0; i < vchGoodPayload.size(); i++)
        vchGoodPayload[i] = (unsigned char)(GetRandInt(256));
    bool fWasEnabled = fSecMsgenabled;
    fSecMsgenabled = true;
    BOOST_REQUIRE_EQUAL(SecureMsgSetHash(vchGood.data(), vchGoodPayload.data(), vchGoodPayload.size()), 0);
    fSecMsgenabled = fWasEnabled;

    std::vector<unsigned char> vchData = Bunch(2, nBucket);
    std::vector<unsigned char> vchShort = Header(nNow, 8);
    vchData.insert(vchData.end(), vchShort.begin(), vchShort.end());
    vchData.insert(vchData.end(), 8, 0x5a);
    vchData.insert(vchData.end(), vchGood.begin(), vchGood.end());
    vchData.insert(vchData.end(), vchGoodPayload.begin(), vchGoodPayload.end());

    TestPeer* pnode = NewPeer();
    Receive(pnode, "smsgMsg", vchData);
    BOOST_CHECK_EQUAL(pnode->Misbehavior(), 0);
    {
        LOCK(cs_smsg);
        BOOST_CHECK(smsgBuckets.count(nBucket) == 1);
        BOOST_CHECK_EQUAL(smsgBuckets[nBucket].setTokens.size(), 1U);
        smsgBuckets.erase(nBucket);
    }
    delete pnode;
}

// A bucket count is checked against the bytes received.
BOOST_AUTO_TEST_CASE(smsg_show_count_checked_against_data_received)
{
    TestPeer* pnode = NewPeer();
    std::vector<unsigned char> vchData;
    Append(vchData, (uint32_t)2);
    Append(vchData, BucketNow());
    BOOST_CHECK(!Receive(pnode, "smsgShow", vchData));
    BOOST_CHECK_EQUAL(QueuedMessages(pnode), 0U);
    BOOST_CHECK_EQUAL(pnode->Misbehavior(), 0);
    delete pnode;
}

// Lists with no entries, and an inventory pass with buckets held.
BOOST_AUTO_TEST_CASE(smsg_empty_lists)
{
    int64_t nBucket = BucketNow();
    TestPeer* pnode = NewPeer();

    std::vector<unsigned char> vchCount;
    Append(vchCount, (uint32_t)0);
    Receive(pnode, "smsgShow", vchCount);

    std::vector<unsigned char> vchTime;
    Append(vchTime, nBucket);
    Receive(pnode, "smsgHave", vchTime);
    Receive(pnode, "smsgWant", vchTime);
    BOOST_CHECK_EQUAL(QueuedMessages(pnode), 0U);

    Receive(pnode, "smsgInv", vchCount);
    BOOST_CHECK_EQUAL(pnode->Misbehavior(), 0);

    // A send pass with a bucket held.
    {
        LOCK(cs_smsg);
        smsgBuckets[nBucket];
    }
    pnode->smsgData.lastSeen = GetAdjustedTime() - 10 * SMSG_SEND_DELAY;
    pnode->smsgData.fEnabled = true;
    pnode->smsgData.nWakeCounter = 0;
    BOOST_CHECK(SecureMsgSendData(pnode, false));

    {
        LOCK(cs_smsg);
        smsgBuckets.erase(nBucket);
    }
    delete pnode;
}

// A list of buckets names no more buckets than a node keeps, and each bucket
// is answered once.
BOOST_AUTO_TEST_CASE(smsg_show_count_at_most_buckets_kept)
{
    int64_t nBucket = BucketNow();
    {
        LOCK(cs_smsg);
        unsigned char sample[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        smsgBuckets[nBucket].setTokens.insert(SecMsgToken(nBucket, sample, 8, 0));
    }
    const uint32_t nMaxBuckets = SMSG_RETENTION / SMSG_BUCKET_LEN + 1;

    // A list naming a bucket held here twice is answered once.
    TestPeer* pnode = NewPeer();
    std::vector<unsigned char> vchShow;
    Append(vchShow, (uint32_t)2);
    Append(vchShow, nBucket);
    Append(vchShow, nBucket);
    BOOST_CHECK(Receive(pnode, "smsgShow", vchShow));
    BOOST_CHECK_EQUAL(QueuedMessages(pnode), 1U);
    BOOST_CHECK_EQUAL(pnode->Misbehavior(), 0);
    delete pnode;

    // A list longer than the buckets a node keeps is refused.
    pnode = NewPeer();
    vchShow.clear();
    Append(vchShow, nMaxBuckets + 1);
    for (uint32_t i = 0; i < nMaxBuckets + 1; i++)
        Append(vchShow, nBucket + (int64_t)(i + 1) * SMSG_BUCKET_LEN);
    BOOST_CHECK(!Receive(pnode, "smsgShow", vchShow));
    BOOST_CHECK_EQUAL(QueuedMessages(pnode), 0U);
    BOOST_CHECK_EQUAL(pnode->Misbehavior(), 1);
    delete pnode;

    LOCK(cs_smsg);
    smsgBuckets.erase(nBucket);
}

static boost::filesystem::path WriteBucketFile(int64_t nBucket, const std::vector<unsigned char>& vchFile)
{
    boost::filesystem::path pathDir = GetDataDir() / "smsgStore";
    boost::filesystem::create_directories(pathDir);
    boost::filesystem::path pathFile = pathDir / (boost::lexical_cast<std::string>(nBucket) + "_01.dat");
    FILE* fp = fopen(pathFile.string().c_str(), "wb");
    BOOST_REQUIRE(fp);
    BOOST_REQUIRE_EQUAL(fwrite(vchFile.data(), 1, vchFile.size(), fp), vchFile.size());
    fclose(fp);
    return pathFile;
}

// The tokens the store's files give for one bucket, with the buckets already
// held set aside meanwhile.
static std::set<SecMsgToken> TokensFromStore(int64_t nBucket)
{
    std::map<int64_t, SecMsgBucket> mapHeld;
    {
        LOCK(cs_smsg);
        mapHeld.swap(smsgBuckets);
    }
    BOOST_CHECK_EQUAL(SecureMsgBuildBucketSet(), 0);
    std::set<SecMsgToken> setTokens;
    LOCK(cs_smsg);
    if (smsgBuckets.count(nBucket))
        setTokens = smsgBuckets[nBucket].setTokens;
    smsgBuckets.swap(mapHeld);
    return setTokens;
}

// Stored records are read at their own lengths: a record shorter than any
// message is passed over whole, and a record longer than any message ends the
// file.
BOOST_AUTO_TEST_CASE(smsg_store_records_read_at_their_length)
{
    int64_t nBucket = BucketNow() - 2 * SMSG_BUCKET_LEN;
    std::vector<unsigned char> vchFile = Header(nBucket, 4);
    vchFile.insert(vchFile.end(), 4, 0x5a);
    std::vector<unsigned char> vchSecond = Header(nBucket + 1, 16);
    vchFile.insert(vchFile.end(), vchSecond.begin(), vchSecond.end());
    vchFile.insert(vchFile.end(), 16, 0x5a);
    boost::filesystem::path pathFile = WriteBucketFile(nBucket, vchFile);

    std::set<SecMsgToken> setTokens = TokensFromStore(nBucket);
    BOOST_REQUIRE_EQUAL(setTokens.size(), 1U);
    BOOST_CHECK_EQUAL(setTokens.begin()->offset, (long int)(SMSG_HDR_LEN + 4));
    boost::filesystem::remove(pathFile);

    nBucket = BucketNow() - 3 * SMSG_BUCKET_LEN;
    vchFile = Header(nBucket, SMSG_MAX_MSG_WORST + 1);
    vchFile.insert(vchFile.end(), 16, 0x5a);
    pathFile = WriteBucketFile(nBucket, vchFile);
    BOOST_CHECK(TokensFromStore(nBucket).empty());
    boost::filesystem::remove(pathFile);
}

// A stored length is checked before a message is retrieved.
BOOST_AUTO_TEST_CASE(smsg_retrieve_checks_stored_length)
{
    int64_t nBucket = BucketNow() - 4 * SMSG_BUCKET_LEN;
    std::vector<unsigned char> vchFile = Header(nBucket, SMSG_MAX_MSG_WORST + 1);
    vchFile.insert(vchFile.end(), 16, 0x5a);
    boost::filesystem::path pathFile = WriteBucketFile(nBucket, vchFile);

    SecMsgToken token(nBucket, NULL, 0, 0);
    std::vector<unsigned char> vchData;
    BOOST_CHECK(SecureMsgRetrieve(token, vchData) != 0);
    BOOST_CHECK(vchData.empty());
    boost::filesystem::remove(pathFile);
}

BOOST_AUTO_TEST_SUITE_END()
