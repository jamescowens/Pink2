// Tests for how ECDSA signatures are decoded before they are verified.
#include <boost/test/unit_test.hpp>
#include <boost/filesystem.hpp>
#include <boost/preprocessor/stringize.hpp>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include "ecdsasig.h"
#include "key.h"
#include "util.h"

namespace {

typedef std::vector<unsigned char> Bytes;

// v as hex without leading zero bytes, "-" for zero: the form the vectors use.
std::string Minimal(const Bytes& v)
{
    size_t i = 0;
    while (i < v.size() && v[i] == 0)
        i++;
    std::string str = HexStr(v.begin() + i, v.end());
    return str.empty() ? "-" : str;
}

// Checks every vector in the file at strPath: "<input hex> <0|1> <r hex> <s hex>", as
// a generator running OpenSSL 1.1.1k's d2i_ECDSA_SIG writes them. Returns the number checked.
int CheckVectors(const std::string& strPath)
{
    std::ifstream file(strPath.c_str());
    BOOST_REQUIRE_MESSAGE(file.good(), "cannot open " << strPath);
    std::string strLine;
    int nChecked = 0, nFailed = 0;
    while (std::getline(file, strLine))
    {
        if (strLine.empty() || strLine[0] == '#')
            continue;
        std::istringstream ss(strLine);
        std::string strIn, strOk, strR, strS;
        ss >> strIn >> strOk >> strR >> strS;
        Bytes vchIn = (strIn == "-") ? Bytes() : ParseHex(strIn);
        Bytes vchR, vchS;
        bool fOk = DecodeECDSASig(vchIn.empty() ? NULL : &vchIn[0], vchIn.size(), vchR, vchS);
        bool fMatch = fOk == (strOk == "1") && (!fOk || (Minimal(vchR) == strR && Minimal(vchS) == strS));
        if (!fMatch && nFailed++ < 20)
            BOOST_ERROR("vector " << strIn << ": decoded " << fOk << " " << Minimal(vchR) << " " << Minimal(vchS)
                        << "; OpenSSL 1.1.1: " << strOk << " " << strR << " " << strS);
        nChecked++;
    }
    BOOST_CHECK_EQUAL(nFailed, 0);
    return nChecked;
}

Bytes Cat(const Bytes& a, const Bytes& b)
{
    Bytes v(a);
    v.insert(v.end(), b.begin(), b.end());
    return v;
}

// A DER element with a short-form length.
Bytes Element(unsigned char tag, const Bytes& content)
{
    Bytes v(1, tag);
    v.push_back((unsigned char)content.size());
    return Cat(v, content);
}

// A DER element whose length is in long form, in nOctets octets (with leading zeros).
Bytes ElementLong(unsigned char tag, const Bytes& content, int nOctets)
{
    Bytes v(1, tag);
    v.push_back((unsigned char)(0x80 | nOctets));
    for (int i = nOctets - 1; i >= 0; i--)
        v.push_back(i < (int)sizeof(size_t) ? (unsigned char)(content.size() >> (8 * i)) : 0);
    return Cat(v, content);
}

// a + b, for big-endian a and b of the same size; one byte longer.
Bytes Add(const Bytes& a, const Bytes& b)
{
    Bytes v(a.size() + 1, 0);
    int nCarry = 0;
    for (size_t i = a.size(); i-- > 0; )
    {
        int nSum = a[i] + b[i] + nCarry;
        v[i + 1] = (unsigned char)nSum;
        nCarry = nSum >> 8;
    }
    v[0] = (unsigned char)nCarry;
    return v;
}

// r and s of a DER signature with short-form lengths.
void Split(const Bytes& vchSig, Bytes& r, Bytes& s)
{
    size_t nR = vchSig[3];
    r.assign(vchSig.begin() + 4, vchSig.begin() + 4 + nR);
    size_t nS = vchSig[5 + nR];
    s.assign(vchSig.begin() + 6 + nR, vchSig.begin() + 6 + nR + nS);
}

} // namespace

BOOST_AUTO_TEST_SUITE(ecdsasig_tests)

// The decoder gives OpenSSL 1.1.1's result for every vector, including r and s.
BOOST_AUTO_TEST_CASE(decode_matches_openssl_111)
{
    namespace fs = boost::filesystem;
    fs::path path = fs::current_path() / "test" / "data" / "ecdsa_sig_der.txt";
#ifdef TEST_DATA_DIR
    if (!fs::exists(path))
        path = fs::path(BOOST_PP_STRINGIZE(TEST_DATA_DIR)) / "ecdsa_sig_der.txt";
#endif
    BOOST_CHECK(CheckVectors(path.string()) > 2000);

    // A larger set from the same generator, when one is given.
    const char* pszMore = getenv("PINK2_ECDSA_SIG_VECTORS");
    if (pszMore)
        BOOST_TEST_MESSAGE("checked " << CheckVectors(pszMore) << " vectors from " << pszMore);
}

// Verify on encodings built from one signature. Each expected result is
// OpenSSL 1.1.1k's, whatever OpenSSL the binary links.
BOOST_AUTO_TEST_CASE(verify_encodings_as_openssl_111)
{
    CKey key;
    key.MakeNewKey(true);
    uint256 hash = GetRandHash();

    // One signature with R and S below 0x80 in their first byte, and one with R's
    // high bit set (so DER pads it with a zero byte).
    Bytes vchSig, r, s, vchSigHigh, rHigh, sHigh;
    while (vchSig.empty() || vchSigHigh.empty())
    {
        Bytes v;
        BOOST_REQUIRE(key.Sign(hash, v));
        Bytes vr, vs;
        Split(v, vr, vs);
        if (vs.size() != 32 || vs[0] >= 0x80 || vs[0] == 0)
            continue;
        if (vchSig.empty() && vr.size() == 32 && vr[0] < 0x80 && vr[0] != 0)
        {
            vchSig = v; r = vr; s = vs;
        }
        if (vchSigHigh.empty() && vr.size() == 33 && vr[0] == 0)
        {
            vchSigHigh = v; rHigh = vr; sHigh = vs;
        }
    }
    const Bytes vchZero(1, 0), vchEoc(2, 0);

    BOOST_CHECK(key.Verify(hash, vchSig));
    BOOST_CHECK(key.Verify(hash, vchSigHigh));
    BOOST_CHECK(key.Verify(hash, Cat(vchSig, vchZero)));

    Bytes vchIndefinite(1, 0x30);
    vchIndefinite.push_back(0x80);
    vchIndefinite = Cat(Cat(vchIndefinite, Cat(Element(0x02, r), Element(0x02, s))), vchEoc);
    BOOST_CHECK(key.Verify(hash, vchIndefinite));
    BOOST_CHECK(key.Verify(hash, Element(0x30, Cat(Element(0x02, Cat(vchZero, r)), Element(0x02, s)))));
    BOOST_CHECK(key.Verify(hash, Element(0x30, Cat(Element(0x02, Bytes(rHigh.begin() + 1, rHigh.end())), Element(0x02, sHigh)))));

    BOOST_CHECK(!key.Verify(hash, Element(0x30, Cat(Cat(Element(0x02, r), Element(0x02, s)), Element(0x02, vchZero)))));
    BOOST_CHECK(!key.Verify(GetRandHash(), vchSig));
    BOOST_CHECK(!key.Verify(hash, Bytes()));
    Bytes vchBad(vchSig);
    vchBad[vchBad.size() - 1] ^= 1;
    BOOST_CHECK(!key.Verify(hash, vchBad));
}

// Verify on edge values of r and s, and on other encodings built from one
// signature. Each expected result is OpenSSL 1.1.1k's, whatever OpenSSL the
// binary links.
BOOST_AUTO_TEST_CASE(verify_edge_encodings_as_openssl_111)
{
    CKey key;
    key.MakeNewKey(true);
    uint256 hash = GetRandHash();

    // A signature with R and S of 32 bytes, each below 0x80 in its first byte.
    Bytes vchSig, r, s;
    while (true)
    {
        BOOST_REQUIRE(key.Sign(hash, vchSig));
        Split(vchSig, r, s);
        if (r.size() == 32 && s.size() == 32 && r[0] != 0 && r[0] < 0x80 && s[0] != 0 && s[0] < 0x80)
            break;
    }
    const Bytes vchZero(1, 0), vchEoc(2, 0);
    const Bytes n = ParseHex("fffffffffffffffffffffffffffffffebaaedce6af48a03bbfd25e8cd0364141");
    const Bytes vchIntR = Element(0x02, r), vchIntS = Element(0x02, s);
    BOOST_REQUIRE(key.Verify(hash, Element(0x30, Cat(vchIntR, vchIntS))));

    // Edge values of r and s.
    BOOST_CHECK(!key.Verify(hash, Element(0x30, Cat(Element(0x02, vchZero), vchIntS))));
    BOOST_CHECK(!key.Verify(hash, Element(0x30, Cat(vchIntR, Element(0x02, vchZero)))));
    BOOST_CHECK(!key.Verify(hash, Element(0x30, Cat(Element(0x02, Bytes()), vchIntS))));
    BOOST_CHECK(!key.Verify(hash, Element(0x30, Cat(Element(0x02, Cat(vchZero, n)), vchIntS))));
    BOOST_CHECK(!key.Verify(hash, Element(0x30, Cat(Element(0x02, Add(r, n)), vchIntS))));
    BOOST_CHECK(!key.Verify(hash, Element(0x30, Cat(Element(0x02, Cat(vchZero, Bytes(32, 0xff))), vchIntS))));
    BOOST_CHECK(!key.Verify(hash, ElementLong(0x30, Cat(ElementLong(0x02, Bytes(200, 0x01), 1), vchIntS), 1)));

    // Other encodings of the same r and s.
    BOOST_CHECK(key.Verify(hash, Element(0x30, Cat(Cat(Bytes(1, 0x1f), vchIntR), vchIntS))));
    BOOST_CHECK(key.Verify(hash, Cat(Bytes(1, 0x3f), Element(0x10, Cat(vchIntR, vchIntS)))));
    BOOST_CHECK(key.Verify(hash, Element(0x30, Cat(ElementLong(0x02, r, 9), vchIntS))));
    BOOST_CHECK(!key.Verify(hash, Element(0x30, Cat(Cat(vchIntR, vchIntS), vchEoc))));
    Bytes vchIndefinite(1, 0x30);
    vchIndefinite.push_back(0x80);
    BOOST_CHECK(!key.Verify(hash, Cat(Cat(Cat(Cat(vchIndefinite, vchIntR), vchEoc), vchIntS), vchEoc)));
}

BOOST_AUTO_TEST_SUITE_END()
