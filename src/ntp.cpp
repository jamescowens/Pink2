#include <algorithm>
#include <iostream>
#include <map>
#include <vector>

#include <unistd.h>
#include <string.h>
#include <time.h>

#include <chrono>
#include <thread>

#include "compat.h"
#include "netbase.h"
#include "util.h"
#include "ntp.h"
#include "ui_interface.h"


// #include "ntp.h"


// This is here to help us know what bytes to pull for what with our bTimeReq[48]
/*
  uint8_t li_vn_mode;      // Eight bits. li, vn, and mode.
                           // li.   Two bits.   Leap indicator.
                           // vn.   Three bits. Version number of the protocol.
                           // mode. Three bits. Client will pick mode 3 for client.

  uint8_t stratum;         // Eight bits. Stratum level of the local clock.
  uint8_t poll;            // Eight bits. Maximum interval between successive messages.
  uint8_t precision;       // Eight bits. Precision of the local clock.

  uint32_t rootDelay;      // 32 bits. Total round trip delay time.
  uint32_t rootDispersion; // 32 bits. Max error aloud from primary clock source.
  uint32_t refId;          // 32 bits. Reference clock identifier.

  uint32_t refTm_s;        // 32 bits. Reference time-stamp seconds.
  uint32_t refTm_f;        // 32 bits. Reference time-stamp fraction of a second.

  uint32_t origTm_s;       // 32 bits. Originate time-stamp seconds.
  uint32_t origTm_f;       // 32 bits. Originate time-stamp fraction of a second.

  uint32_t rxTm_s;         // 32 bits. Received time-stamp seconds.
  uint32_t rxTm_f;         // 32 bits. Received time-stamp fraction of a second.

  uint32_t txTm_s;         // 32 bits and the most important field the client cares about. Transmit time-stamp seconds.
  uint32_t txTm_f;         // 32 bits. Transmit time-stamp fraction of a second.

  48 bits total, hence bTimeReq[48]
*/


using namespace std;
static const uint64_t nNTPUnix = 2208988800ull;

static int64_t SteadyMicros()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

static int64_t SystemMicros()
{
    return boost::chrono::duration_cast<boost::chrono::microseconds>(boost::chrono::system_clock::now().time_since_epoch()).count();
}

bool NTPClockStepped(int64_t nSystemElapsedMicros, int64_t nSteadyElapsedMicros)
{
    int64_t nDiff = nSystemElapsedMicros - nSteadyElapsedMicros;
    return nDiff > 1000000 || nDiff < -1000000;
}

bool ParseNTPReply(const unsigned char* pReply, int nLen, int64_t& nServerMicros)
{
    if (nLen < 48)
        return false;

    // A server that is not synchronized (leap indicator 3) or sends a
    // kiss-o'-death (stratum 0) has no time to give.
    if ((pReply[0] >> 6) == 3 || pReply[1] == 0)
        return false;

    // Grab the transmit time in seconds at [40] (Note: NTP is from Jan 1, 1900)
    // and its fraction of a second at [44] (Note: Fraction is N/2^32).
    uint32_t tSeconds = 0;
    uint32_t tFraction = 0;
    memcpy(&tSeconds, &pReply[40], 4);
    memcpy(&tFraction, &pReply[44], 4);
    tSeconds = ntohl(tSeconds);
    tFraction = ntohl(tFraction);

    // Make sure we actually got the time. NTP servers that respond but aren't able
    // to give us an accurate time as requested instead send us the uint32 max.
    if (std::numeric_limits<uint32_t>::max() - tSeconds <= 10)
        return false;

    // Subtract the UNIX Epoch from NTP Time (Jan 1, 1970 - Jan 1, 1900)
    int64_t nEpoch = (int64_t)tSeconds - (int64_t)nNTPUnix;
    if (nEpoch < 0)
        nEpoch += ((int64_t)1 << 32); // NTP Rolled over int32 limit. Happens in Y2036.

    nServerMicros = nEpoch * 1000000 + (int64_t)(((uint64_t)tFraction * 1000000) >> 32);
    return true;
}

// Asks one server for the time. On success, nServerAtRef is the server's time,
// in microseconds since 1970, as of the local steady-clock time nSteadyRef,
// and strServer is the address that answered.
static bool GetNTPTime(const char *addrConnect, int64_t nSteadyRef, int64_t& nServerAtRef, string& strServer)
{
    // We're doing a lot of this by hand instead of using our classes in netbase.cpp
    // because that hasn't been set up for UDP requests. This can be moved into netbase
    // should we ever need UDP support for any other reason, but for now this is fine.

    // Use getaddrinfo() with support code from netbase.cpp.
    // getaddrinfo() is required to be thread safe (RFC3493).
    // https://tools.ietf.org/html/rfc3493#section-6.1
    struct addrinfo aiHint;
    memset(&aiHint, 0, sizeof(struct addrinfo));

    aiHint.ai_socktype = SOCK_DGRAM;
    aiHint.ai_family = AF_INET;

    struct addrinfo *aiList = NULL;
    if (getaddrinfo(addrConnect, "123", &aiHint, &aiList))
        return false;

    // Standard UDP socket.
    SOCKET socketNTP = INVALID_SOCKET;
    struct addrinfo *aiRes = aiList;
    for (; aiRes != NULL; aiRes = aiRes->ai_next)
    {
        socketNTP = socket(aiRes->ai_family , aiRes->ai_socktype, aiRes->ai_protocol);
        if (socketNTP == INVALID_SOCKET)
            continue;

        // Set our timeout to 2 seconds.
#ifdef WIN32
        DWORD timeout = 2000;
        setsockopt(socketNTP, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));
#else
        struct timeval tv;
        tv.tv_sec = 2;
        tv.tv_usec = 0;
        setsockopt(socketNTP, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof(tv));
#endif

        if (connect(socketNTP, (struct sockaddr*) aiRes->ai_addr, aiRes->ai_addrlen) == SOCKET_ERROR)
        {
            closesocket(socketNTP);
            continue;
        }

        break;
    }

    if (aiRes == NULL)
    {
        freeaddrinfo(aiList);
        return false;
    }
    strServer = CNetAddr(((struct sockaddr_in*)aiRes->ai_addr)->sin_addr).ToStringIP();
    freeaddrinfo(aiList);

    // Our buffer for our request from NTP. See note above for its structure.
    // Note: we're not bothering with the struct. We're just grabbing what we need.
    unsigned char bTimeReq[48];
    memset(&bTimeReq, 0, 48);

    // Set the first byte so NTP knows what to send us.
    // Leap Indicator = 0
    // Version = 3
    // Mode 3
    bTimeReq[0] = 0x1b;

    // The round trip is timed on the steady clock, which the system clock
    // being set does not move.
    int64_t nSendSteady = SteadyMicros();
    int n = send(socketNTP, (char*)&bTimeReq, 48, 0);
    if (n == SOCKET_ERROR)
    {
        closesocket(socketNTP);
        return false;
    }

    n = recv(socketNTP, (char*)&bTimeReq, 48, 0);
    int64_t nRecvSteady = SteadyMicros();
    closesocket(socketNTP);

    int64_t nServerMicros = 0;
    if (!ParseNTPReply(bTimeReq, n, nServerMicros))
        return false;

    // The server's time when its reply arrived: it sent the reply about half
    // a round trip earlier.
    int64_t nServerAtRecv = nServerMicros + (nRecvSteady - nSendSteady) / 2;
    nServerAtRef = nServerAtRecv - (nRecvSteady - nSteadyRef);
    return true;
}

// One query per pool server number, run in parallel. Read after the
// threads are joined.
static int64_t ntpOffsetMicros[4];
static bool ntpGood[4];
static string ntpServer[4];

void *threadGetNTPTime(int nServer, const string strPool, int64_t nSteadyRef, int64_t nSystemRef)
{
    std::string strAddress = strPool;
    if (nServer > 3)
        return nullptr;

    // User set :// or tried to use a port (org:###)
    // or is trying to use something other than ntp.org.
    // Drop whatever they set and just use the default.
    if (strAddress == "" || strAddress.find(":") != std::string::npos || strAddress.find("pool.ntp.org") == std::string::npos)
        strAddress = "pool.ntp.org";

    // Prepend pool server number.
    strAddress = to_string(nServer) + "." + strAddress;

    int64_t nServerAtRef = 0;
    string strServer;
    if (GetNTPTime(strAddress.c_str(), nSteadyRef, nServerAtRef, strServer))
    {
        ntpOffsetMicros[nServer] = nServerAtRef - nSystemRef;
        ntpServer[nServer] = strServer;
        ntpGood[nServer] = true;
    }

    return nullptr;
}

bool SetNTPOffset(const string &strPool)
{
    // Server time minus our time, in microseconds, the latest from each
    // server that answered.
    map<string, int64_t> mapServerOffset;

    // Up to four rounds of four queries, until four servers have answered.
    for (int nRound = 1; nRound <= 4 && mapServerOffset.size() < 4; nRound++)
    {
        if (fShutdown)
            return false;

        for (int i = 0; i < 4; i++)
            ntpGood[i] = false;

        int64_t nSteadyStart = SteadyMicros();
        int64_t nSystemStart = SystemMicros();

        // Any regional ntp pool can be used. But we prepend the number for NTP's randomized selection.
        // By default we use pool.ntp.org - which generally selects pools that are appropriate for your ip.
        // https://www.ntppool.org/en/use.html
        // https://www.pool.ntp.org/zone/@
        boost::thread nGet1(threadGetNTPTime, 0, strPool, nSteadyStart, nSystemStart);
        boost::thread nGet2(threadGetNTPTime, 1, strPool, nSteadyStart, nSystemStart);
        boost::thread nGet3(threadGetNTPTime, 2, strPool, nSteadyStart, nSystemStart);
        boost::thread nGet4(threadGetNTPTime, 3, strPool, nSteadyStart, nSystemStart);

        // Each query ends within its 2 s receive timeout.
        nGet1.join();
        nGet2.join();
        nGet3.join();
        nGet4.join();

        // If the system clock was set during the round, its replies do not
        // compare with our clock: ask again.
        if (NTPClockStepped(SystemMicros() - nSystemStart, SteadyMicros() - nSteadyStart))
            continue;

        for (int i = 0; i < 4; i++)
            if (ntpGood[i])
                mapServerOffset[ntpServer[i]] = ntpOffsetMicros[i];
    }

    if (mapServerOffset.size() < NTP_MIN_SERVERS)
    {
        printf("NTP: %u servers answered, %u needed: offset not set\n", (unsigned int)mapServerOffset.size(), NTP_MIN_SERVERS);
        return false;
    }

    vector<int64_t> vOffsetMicros;
    for (map<string, int64_t>::const_iterator it = mapServerOffset.begin(); it != mapServerOffset.end(); ++it)
        vOffsetMicros.push_back(it->second);

    int64_t nTimeOffset = 0;
    if (!NTPOffsetFromSamples(vOffsetMicros, nTimeOffset))
        return false;

    SetTimeOffset(nTimeOffset);
    std::sort(vOffsetMicros.begin(), vOffsetMicros.end());
    printf("NTP: offset %+" PRId64 " s from %u servers (samples %+.3f to %+.3f ms)\n", nTimeOffset,
           (unsigned int)vOffsetMicros.size(), vOffsetMicros.front() / 1000.0, vOffsetMicros.back() / 1000.0);

    // Beyond NTP_WARN_OFFSET the user is also told that the computer's clock
    // is off.
    string strClockWarning = _("Warning: Please check that your computer's date and time are correct! "
                               "If your clock is wrong Pinkcoin will not work properly.");
    if (nTimeOffset > NTP_WARN_OFFSET || nTimeOffset < -NTP_WARN_OFFSET)
    {
        strMiscWarning = strClockWarning;
        printf("*** %s (NTP time differs from the system clock by %+" PRId64 " s)\n", strClockWarning.c_str(), nTimeOffset);
    }
    else if (strMiscWarning == strClockWarning)
        strMiscWarning = "";

    return true;
}

void *threadNTPUpdate(const string &strNTPool)
{
    // If SetNTPOffset fails, we fall back on local/peer time, depending on
    // user settings. What we're using is visible from the rpc command 'getinfo'
    fNTPSuccess = SetNTPOffset(strNTPool);
    int64_t nLastSuccess = SteadyMicros();

    CNTPRefreshSchedule schedule;

    // We use steady_clock here so we can be completely agnostic about the system
    // time while we sleep.
    int64_t nSystemPrev = SystemMicros();
    int64_t nSteadyPrev = SteadyMicros();

    while (!fShutdown)
    {
        std::this_thread::sleep_for(std::chrono::seconds(1));

        // If the system clock moved differently from the steady clock, ask NTP
        // again soon, and leave the offset as it is until then.
        int64_t nSystemNow = SystemMicros();
        int64_t nSteadyNow = SteadyMicros();
        schedule.Tick(NTPClockStepped(nSystemNow - nSystemPrev, nSteadyNow - nSteadyPrev));
        nSystemPrev = nSystemNow;
        nSteadyPrev = nSteadyNow;

        if (schedule.Due())
        {
            bool fSuccess = SetNTPOffset(strNTPool);
            if (fSuccess)
            {
                fNTPSuccess = true;
                nLastSuccess = SteadyMicros();
            }
            // Only set fNTPSuccess to false after 24 hours of
            // not having a successful update from NTP.
            else if (SteadyMicros() - nLastSuccess > (int64_t)24 * 60 * 60 * 1000000)
                fNTPSuccess = false;
            schedule.Done(fSuccess);

            nSystemPrev = SystemMicros();
            nSteadyPrev = SteadyMicros();
        }
    }

    return nullptr;
}

bool NTPOffsetFromSamples(std::vector<int64_t> vOffsetMicros, int64_t& nOffsetRet)
{
    if (vOffsetMicros.empty())
        return false;
    std::sort(vOffsetMicros.begin(), vOffsetMicros.end());
    size_t n = vOffsetMicros.size();
    int64_t nMedianMicros = vOffsetMicros[n / 2];
    if (n % 2 == 0)
        nMedianMicros = vOffsetMicros[n / 2 - 1] + (vOffsetMicros[n / 2] - vOffsetMicros[n / 2 - 1]) / 2;
    nOffsetRet = nMedianMicros / 1000000;
    return true;
}

void CNTPRefreshSchedule::Tick(bool fClockStepped)
{
    nSinceRefresh++;
    if (fClockStepped)
    {
        // At once, but not within NTP_MIN_REFRESH_GAP of the last refresh.
        nDueAt = std::min(nDueAt, std::max(nSinceRefresh, NTP_MIN_REFRESH_GAP));
        fRetryAfterStep = true;
    }
}

void CNTPRefreshSchedule::Done(bool fSuccess)
{
    nSinceRefresh = 0;
    nDueAt = (!fSuccess && fRetryAfterStep) ? NTP_MIN_REFRESH_GAP : NTP_REFRESH_INTERVAL;
    fRetryAfterStep = false;
}
