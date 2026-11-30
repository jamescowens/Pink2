#ifndef NTP_H
#define NTP_H
#include <stdint.h>
#include <string>
#include <vector>

extern bool fNTPSuccess;
bool SetNTPOffset(const std::string &strPool);
void *threadNTPUpdate(const std::string &strNTPool);

/** Seconds between NTP refreshes. */
static const int NTP_REFRESH_INTERVAL = 3600;
/** Fewest seconds between NTP refreshes, also after the system clock steps. */
static const int NTP_MIN_REFRESH_GAP = 60;
/** Fewest distinct servers whose answers set the offset. */
static const unsigned int NTP_MIN_SERVERS = 3;
/** Beyond this many seconds, the clock warning is also shown. */
static const int64_t NTP_WARN_OFFSET = 70 * 60;

/** The offset in seconds: the median of server time minus our time, in
 *  microseconds. False when there are no samples. */
bool NTPOffsetFromSamples(std::vector<int64_t> vOffsetMicros, int64_t& nOffsetRet);

/** The transmit time of an SNTP reply, in microseconds since 1970. False for a
 *  short reply, an unsynchronized server or a kiss-o'-death. */
bool ParseNTPReply(const unsigned char* pReply, int nLen, int64_t& nServerMicros);

/** True when the system clock moved more than a second differently from the
 *  steady clock over the same interval. */
bool NTPClockStepped(int64_t nSystemElapsedMicros, int64_t nSteadyElapsedMicros);

/** When the next NTP refresh is due: every NTP_REFRESH_INTERVAL seconds, at
 *  once after the system clock steps (but not within NTP_MIN_REFRESH_GAP of the
 *  last refresh), and once more NTP_MIN_REFRESH_GAP later if that fails. */
class CNTPRefreshSchedule
{
public:
    int nSinceRefresh;
    int nDueAt;
    bool fRetryAfterStep;

    CNTPRefreshSchedule() : nSinceRefresh(0), nDueAt(NTP_REFRESH_INTERVAL), fRetryAfterStep(false) {}
    /** One second has passed. */
    void Tick(bool fClockStepped);
    bool Due() const { return nSinceRefresh >= nDueAt; }
    void Done(bool fSuccess);
};

#endif // NTP_H
