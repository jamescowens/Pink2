#include <boost/test/unit_test.hpp>

#include <boost/filesystem.hpp>
#include <boost/filesystem/fstream.hpp>

#include <string>
#include <vector>

#ifndef WIN32
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#endif

#include "base58.h"
#include "bitcoinrpc.h"
#include "init.h"
#include "key.h"
#include "util.h"
#include "wallet.h"

using namespace json_spirit;

// Wallet dumps: dumpwallet writes only a new file, created readable by its
// owner; a name without a directory is in the data directory, for
// importwallet too; a dump whose writes fail is removed; labels escape every
// byte outside letters, digits and a few punctuation marks.

namespace fs = boost::filesystem;

static Array Params(const std::string& str)
{
    Array params;
    params.push_back(str);
    return params;
}

static std::string ReadFile(const fs::path& path)
{
    fs::ifstream file(path);
    return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

static bool PlainLabelByte(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '-' || c == '_' || c == '.' || c == ',' || c == ':' || c == '@' || c == '+' || c == '/';
}

// Runs a call with the working directory set to a new empty directory.
struct ElsewhereDir
{
    fs::path pathOld;
    fs::path pathNew;
    ElsewhereDir()
    {
        pathOld = fs::current_path();
        pathNew = fs::temp_directory_path() / fs::unique_path("rpcdump_cwd_%%%%-%%%%");
        fs::create_directories(pathNew);
        fs::current_path(pathNew);
    }
    ~ElsewhereDir()
    {
        fs::current_path(pathOld);
        fs::remove_all(pathNew);
    }
};

#ifndef WIN32
// Sets a small file size limit for this process while it is in scope.
struct SmallFileLimit
{
    struct rlimit rlimKept;
    void (*pfnKept)(int);
    explicit SmallFileLimit(rlim_t nBytes)
    {
        BOOST_REQUIRE_EQUAL(getrlimit(RLIMIT_FSIZE, &rlimKept), 0);
        struct rlimit rlimSmall = rlimKept;
        rlimSmall.rlim_cur = nBytes;
        pfnKept = signal(SIGXFSZ, SIG_IGN);
        BOOST_REQUIRE_EQUAL(setrlimit(RLIMIT_FSIZE, &rlimSmall), 0);
    }
    ~SmallFileLimit()
    {
        setrlimit(RLIMIT_FSIZE, &rlimKept);
        signal(SIGXFSZ, pfnKept);
    }
};
#endif

BOOST_AUTO_TEST_SUITE(rpcdump_tests)

BOOST_AUTO_TEST_CASE(dumpwallet_writes_only_a_new_file)
{
    fs::path path = GetDataDir() / "dump-taken.txt";
    {
        fs::ofstream file(path);
        file << "kept";
    }
    BOOST_CHECK_THROW(dumpwallet(Params(path.string()), false), Object);
    BOOST_CHECK_EQUAL(ReadFile(path), "kept");
    fs::remove(path);

#ifndef WIN32
    // The same holds for a symbolic link, even one whose target does not exist.
    fs::path pathLink = GetDataDir() / "dump-link.txt";
    fs::path pathTarget = GetDataDir() / "dump-link-target.txt";
    fs::create_symlink(pathTarget, pathLink);
    BOOST_CHECK_THROW(dumpwallet(Params(pathLink.string()), false), Object);
    BOOST_CHECK(!fs::exists(pathTarget));
    fs::remove(pathLink);
#endif
}

BOOST_AUTO_TEST_CASE(dumpwallet_bare_name_in_data_dir)
{
    ElsewhereDir elsewhere;
    BOOST_REQUIRE_NO_THROW(dumpwallet(Params("dump-bare.txt"), false));
    BOOST_CHECK(fs::exists(GetDataDir() / "dump-bare.txt"));
    BOOST_CHECK(!fs::exists(elsewhere.pathNew / "dump-bare.txt"));
    BOOST_CHECK(ReadFile(GetDataDir() / "dump-bare.txt").find("# End of dump\n") != std::string::npos);

#ifndef WIN32
    struct stat st;
    BOOST_REQUIRE_EQUAL(stat((GetDataDir() / "dump-bare.txt").string().c_str(), &st), 0);
    BOOST_CHECK_EQUAL(st.st_mode & 0777, 0600);
#endif
    fs::remove(GetDataDir() / "dump-bare.txt");
}

// A label holding every printable ASCII character is dumped with each byte
// outside the plain set as %XX, and importwallet reads it back, from a bare
// name in the data directory.
BOOST_AUTO_TEST_CASE(dumpwallet_label_escaping_round_trip)
{
    std::string strLabel;
    for (int c = 32; c < 127; c++)
        strLabel += (char) c;

    CKey key;
    key.MakeNewKey(true);
    CKeyID keyID = key.GetPubKey().GetID();
    BOOST_REQUIRE(pwalletMain->AddKey(key));
    BOOST_REQUIRE(pwalletMain->SetAddressBookName(keyID, strLabel));

    ElsewhereDir elsewhere;
    BOOST_REQUIRE_NO_THROW(dumpwallet(Params("dump-labels.txt"), false));
    std::string strDump = ReadFile(GetDataDir() / "dump-labels.txt");

    std::string strAddr = CBitcoinAddress(keyID).ToString();
    size_t nAddr = strDump.find("# addr=" + strAddr);
    BOOST_REQUIRE(nAddr != std::string::npos);
    size_t nLine = strDump.rfind('\n', nAddr) + 1;
    std::string strLine = strDump.substr(nLine, nAddr - nLine);
    size_t nLabel = strLine.find("label=");
    BOOST_REQUIRE(nLabel != std::string::npos);
    std::string strEncoded = strLine.substr(nLabel + 6);
    while (!strEncoded.empty() && strEncoded[strEncoded.size() - 1] == ' ')
        strEncoded.erase(strEncoded.size() - 1);

    std::string strExpected;
    for (size_t i = 0; i < strLabel.size(); i++)
    {
        unsigned char c = strLabel[i];
        if (PlainLabelByte(c))
            strExpected += (char) c;
        else
            strExpected += "%" + HexStr(&c, &c + 1);
    }
    BOOST_CHECK_EQUAL(strEncoded, strExpected);

    // Read back into an empty wallet.
    CWallet walletEmpty;
    CWallet* pwalletKept = pwalletMain;
    pwalletMain = &walletEmpty;
    BOOST_CHECK_NO_THROW(importwallet(Params("dump-labels.txt"), false));
    pwalletMain = pwalletKept;
    BOOST_CHECK(walletEmpty.HaveKey(keyID));
    BOOST_CHECK(walletEmpty.mapAddressBook.count(keyID) && walletEmpty.mapAddressBook[keyID] == strLabel);

    fs::remove(GetDataDir() / "dump-labels.txt");
}

#ifndef WIN32
// When its writes fail, dumpwallet throws and no dump file remains.
BOOST_AUTO_TEST_CASE(dumpwallet_incomplete_dump_removed)
{
    fs::path path = GetDataDir() / "dump-short.txt";

    bool fThrew = false;
    {
        SmallFileLimit limit(16); // shorter than any dump header
        try {
            dumpwallet(Params(path.string()), false);
        } catch (const Object&) {
            fThrew = true;
        }
    }

    BOOST_CHECK(fThrew);
    BOOST_CHECK(!fs::exists(path));
    if (fs::exists(path))
        fs::remove(path);
}
#endif

BOOST_AUTO_TEST_SUITE_END()
