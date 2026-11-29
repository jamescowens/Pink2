#include <boost/test/unit_test.hpp>

#ifndef WIN32
#include <boost/foreach.hpp>
#include <boost/thread.hpp>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <string>

#include "netbase.h"
#include "util.h"

// A one-connection SOCKS5 proxy on 127.0.0.1 for the tests. It answers the
// greeting, reads the request, and then sends strReply (or nothing), after
// nDelayMs.
struct FakeSocks5 {
    int fdListen;
    unsigned short nPort;
    std::string strReply;
    bool fReply;
    int nDelayMs;
    boost::thread thread;

    FakeSocks5(const std::string& strReplyIn, bool fReplyIn, int nDelayMsIn = 0) : strReply(strReplyIn), fReply(fReplyIn), nDelayMs(nDelayMsIn)
    {
        fdListen = socket(AF_INET, SOCK_STREAM, 0);
        BOOST_REQUIRE(fdListen >= 0);
        sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        sa.sin_port = 0;
        BOOST_REQUIRE(bind(fdListen, (sockaddr*)&sa, sizeof(sa)) == 0);
        socklen_t len = sizeof(sa);
        BOOST_REQUIRE(getsockname(fdListen, (sockaddr*)&sa, &len) == 0);
        nPort = ntohs(sa.sin_port);
        BOOST_REQUIRE(listen(fdListen, 1) == 0);
        thread = boost::thread(boost::bind(&FakeSocks5::Serve, this));
    }

    void Serve()
    {
        int fd = accept(fdListen, NULL, NULL);
        if (fd < 0)
            return;
        char buf[512];
        if (recv(fd, buf, 3, MSG_WAITALL) == 3 && send(fd, "\5\0", 2, 0) == 2)
        {
            // version, command, reserved, type 3, length, name, port
            if (recv(fd, buf, 5, MSG_WAITALL) == 5)
            {
                int nName = (unsigned char)buf[4];
                if (recv(fd, buf, nName + 2, MSG_WAITALL) == nName + 2 && fReply)
                {
                    MilliSleep(nDelayMs);
                    send(fd, strReply.data(), strReply.size(), 0);
                }
            }
        }
        // Hold the connection until the client closes it.
        while (recv(fd, buf, sizeof(buf), 0) > 0) {}
        close(fd);
    }

    ~FakeSocks5()
    {
        shutdown(fdListen, SHUT_RDWR);
        close(fdListen);
        thread.join();
    }
};

// Connect to a name through the fake proxy: with a name proxy set, the name
// is never looked up, so nothing leaves the host.
static bool ConnectThroughProxy(unsigned short nPort, SOCKET& hSocket, int nTimeout)
{
    BOOST_REQUIRE(SetNameProxy(CService(CNetAddr("127.0.0.1"), nPort), 5));
    CService addr;
    bool fRet = ConnectSocketByName(addr, hSocket, "pink.invalid:9134", 9134, nTimeout);
    SetNameProxy(CService(), 0); // no proxy again
    return fRet;
}

BOOST_AUTO_TEST_SUITE(socks_tests)

// A proxy answers a CONNECT only once it has reached the destination, which
// can take longer than the connect timeout: the handshake waits for it.
BOOST_AUTO_TEST_CASE(socks5_slow_reply_waits)
{
    // version, success, reserved, type 1 (IPv4), address, port
    std::string strReply("\5\0\0\1\x7f\0\0\1\x23\xae", 10);
    FakeSocks5 proxy(strReply, true, 1000);
    SOCKET hSocket = INVALID_SOCKET;
    BOOST_CHECK(ConnectThroughProxy(proxy.nPort, hSocket, 200));
    if (hSocket != INVALID_SOCKET)
        closesocket(hSocket);
}

BOOST_AUTO_TEST_CASE(socks5_silent_proxy_times_out)
{
    int nSaved = nSocksHandshakeTimeout;
    nSocksHandshakeTimeout = 500;
    FakeSocks5 proxy("", false);
    SOCKET hSocket = INVALID_SOCKET;
    int64_t nStart = GetTimeMillis();
    BOOST_CHECK(!ConnectThroughProxy(proxy.nPort, hSocket, 500));
    int64_t nElapsed = GetTimeMillis() - nStart;
    BOOST_TEST_MESSAGE("silent proxy: returned after " << nElapsed << " ms");
    BOOST_CHECK(nElapsed < 3000);
    nSocksHandshakeTimeout = nSaved;
}

BOOST_AUTO_TEST_SUITE_END()
#endif
