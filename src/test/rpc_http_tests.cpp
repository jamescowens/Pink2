#include <boost/test/unit_test.hpp>

#include <map>
#include <sstream>
#include <string>

#include "bitcoinrpc.h"

// The HTTP readers in bitcoinrpc.cpp.
bool ReadHTTPRequestLine(std::basic_istream<char>& stream, int &proto, std::string& http_method, std::string& http_uri);
int ReadHTTPHeaders(std::basic_istream<char>& stream, std::map<std::string, std::string>& mapHeadersRet);
int ReadHTTPMessage(std::basic_istream<char>& stream, std::map<std::string, std::string>& mapHeadersRet, std::string& strMessageRet, int nProto);

BOOST_AUTO_TEST_SUITE(rpc_http_tests)

BOOST_AUTO_TEST_CASE(http_request_line)
{
    int nProto = 0;
    std::string strMethod, strURI;
    std::istringstream ss("POST / HTTP/1.1\r\n");
    BOOST_CHECK(ReadHTTPRequestLine(ss, nProto, strMethod, strURI));
    BOOST_CHECK_EQUAL(strMethod, "POST");
    BOOST_CHECK_EQUAL(strURI, "/");
    BOOST_CHECK_EQUAL(nProto, 1);

    // A request line longer than MAX_HTTP_LINE_LENGTH is refused.
    std::istringstream ssLong("POST /" + std::string(MAX_HTTP_LINE_LENGTH, 'a') + " HTTP/1.1\r\n");
    BOOST_CHECK(!ReadHTTPRequestLine(ssLong, nProto, strMethod, strURI));
}

BOOST_AUTO_TEST_CASE(http_headers)
{
    std::map<std::string, std::string> mapHeaders;
    std::istringstream ss("Host: 127.0.0.1\r\nContent-Length: 5\r\nAuthorization: Basic eDp5\r\n\r\nhello");
    BOOST_CHECK_EQUAL(ReadHTTPHeaders(ss, mapHeaders), 5);
    BOOST_CHECK_EQUAL(mapHeaders["authorization"], "Basic eDp5");

    // A header line longer than MAX_HTTP_LINE_LENGTH is refused.
    mapHeaders.clear();
    std::istringstream ssLong("X-Long: " + std::string(MAX_HTTP_LINE_LENGTH, 'b') + "\r\nContent-Length: 5\r\n\r\nhello");
    BOOST_CHECK_EQUAL(ReadHTTPHeaders(ssLong, mapHeaders), -1);

    // So are more than MAX_HTTP_HEADERS header lines.
    std::string strMany;
    for (int i = 0; i <= MAX_HTTP_HEADERS; i++)
        strMany += strprintf("X-Header-%d: x\r\n", i);
    mapHeaders.clear();
    std::istringstream ssMany(strMany + "\r\n");
    BOOST_CHECK_EQUAL(ReadHTTPHeaders(ssMany, mapHeaders), -1);
}

BOOST_AUTO_TEST_CASE(http_message)
{
    std::map<std::string, std::string> mapHeaders;
    std::string strBody;
    std::istringstream ss("Content-Length: 5\r\n\r\nhello");
    BOOST_CHECK_EQUAL(ReadHTTPMessage(ss, mapHeaders, strBody, 1), HTTP_OK);
    BOOST_CHECK_EQUAL(strBody, "hello");
    BOOST_CHECK_EQUAL(mapHeaders["connection"], "keep-alive");

    std::istringstream ssBad("X-Long: " + std::string(MAX_HTTP_LINE_LENGTH, 'b') + "\r\n\r\n");
    BOOST_CHECK(ReadHTTPMessage(ssBad, mapHeaders, strBody, 1) != HTTP_OK);
}

BOOST_AUTO_TEST_SUITE_END()
