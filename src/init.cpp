// Copyright (c) 2009-2010 Satoshi Nakamoto
// Copyright (c) 2009-2012 The Bitcoin developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.
#include "txdb.h"
#include "walletdb.h"
#include "stakedb.h"
#include "bitcoinrpc.h"
#include "net.h"
#include "ntp.h"
#include "init.h"
#include "util.h"
#include "ui_interface.h"
#include "checkpoints.h"
#include "smessage.h"

#include <boost/filesystem.hpp>
#include <boost/filesystem/fstream.hpp>
#include <boost/interprocess/sync/file_lock.hpp>
#include <boost/algorithm/string/join.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <openssl/crypto.h>
#include <cstdlib>

#ifndef WIN32
#include <signal.h>
#include <unistd.h>
#else
#include <io.h>
#endif


using namespace std;
using namespace boost;

CWallet* pwalletMain;
CWallet* pstakeDB;
CClientUIInterface uiInterface;
bool fConfChange;
bool fNTPSuccess;
unsigned int nNodeLifespan;
unsigned int nDerivationMethodIndex;
bool fUseFastIndex;
enum Checkpoints::CPMode CheckpointsMode;

// Init stages reached, so Shutdown() undoes only what was done. In particular an
// instance that failed to lock the data directory must not touch it: another
// instance owns it.
static bool fInitDataDirLocked = false;   // the lock step passed (a forked child inherits this)
static bool fInitBlockIndexLoaded = false;
static bool fInitWalletLoaded = false;
static bool fInitStakeDBLoaded = false;
static bool fInitNodeStarted = false;
#if !defined(QT_GUI)
static bool fForkedParent = false;        // -daemon: this process is the parent that forked
#endif

//////////////////////////////////////////////////////////////////////////////
//
// Shutdown
//

// Thread entry for the NTP sync thread; parg is a heap std::string with the
// pool name, kept for the life of the process.
static void ThreadNTPUpdateEntry(void* parg)
{
    threadNTPUpdate(*static_cast<std::string*>(parg));
}

#ifdef PINK2_SHUTDOWN_TEST_HOOKS
static void ThreadShutdownStragglerTest(void* parg)
{
    MilliSleep(60000);
}

// Test builds only: a registered thread that ignores fShutdown while it holds the wallet DB
// environment's lock, so the forced path's flush cannot take it.
static void ThreadShutdownStragglerLockTest(void* parg)
{
    LOCK(bitdb.cs_db);
    MilliSleep(120000);
}

// Test builds only: a registered thread that, once a stop is requested, keeps
// writing to debug.log and ignores fShutdown. When debug.log is a pipe that is not
// being read, its write blocks while it holds the debug log's lock. It starts
// writing at once, so its write blocks before shutdown writes its first line.
static void ThreadShutdownLogLockTest(void* parg)
{
    while (!fRequestShutdown)
        MilliSleep(10);
    for (unsigned int n = 0; ; n++)
    {
        printf("test-loglock %u: written after the shutdown request\n", n);
        if (n >= 2000)
            MilliSleep(1);
    }
}
#endif

void ExitTimeout(void* parg)
{
#ifdef WIN32
    MilliSleep(5000);
    ExitProcess(0);
#endif
}

void StartShutdown()
{
    // One request flag for every build: the daemon's main thread waits for it in
    // AppInit(), the GUI polls it, and init checks it between stages, so a request
    // made at any time is acted on.
    fRequestShutdown = true;
#ifdef QT_GUI
    // ensure we leave the Qt main loop for a clean GUI exit (Shutdown() is called in bitcoin.cpp afterwards)
    uiInterface.QueueShutdown();
#endif
}

static int64_t nShutdownStartMillis = 0;

// A thread that did not stop may hold a lock that shutdown needs, the debug log's
// among them, so shutdown's own log lines can block as well as its flushes. A
// watchdog, armed before shutdown writes anything, ends the process with status 1
// unless every thread is joined within the deadline, or the forced path's flush
// finishes within 10 s of starting. Its state is allocated once and never freed,
// like the debug log's lock.
static boost::mutex* const pmutexShutdownWatchdog = new boost::mutex();
static boost::condition_variable* const pcondShutdownWatchdog = new boost::condition_variable();
static boost::thread* pthreadShutdownWatchdog = NULL;
static boost::chrono::steady_clock::time_point tpShutdownWatchdog;
static bool fShutdownWatchdogDisarmed = false;

// Writes the watchdog's message to stderr with write(), which takes no stdio lock.
// The debug log's own lock may be the one that is held, so it is not used.
static void ThreadShutdownWatchdogMessage()
{
    static const char msg[] = "Shutdown: did not finish in time; exiting with status 1\n";
#ifdef WIN32
    int nWritten = _write(2, msg, sizeof(msg) - 1);
#else
    ssize_t nWritten = write(STDERR_FILENO, msg, sizeof(msg) - 1);
#endif
    (void)nWritten;
}

static void ThreadShutdownWatchdog()
{
    boost::unique_lock<boost::mutex> lock(*pmutexShutdownWatchdog);
    while (!fShutdownWatchdogDisarmed && boost::chrono::steady_clock::now() < tpShutdownWatchdog)
        pcondShutdownWatchdog->wait_until(lock, tpShutdownWatchdog);
    if (fShutdownWatchdogDisarmed)
        return;
    // The message is best effort, and the exit does not wait for it: stderr may
    // block, or another thread may hold its stdio lock.
    try
    {
        boost::thread threadMessage(ThreadShutdownWatchdogMessage);
        threadMessage.try_join_for(boost::chrono::milliseconds(100));
        std::_Exit(1);
    }
    catch (...)
    {
    }
    std::_Exit(1);
}

void ArmShutdownWatchdog(int64_t nMillis)
{
    const boost::chrono::steady_clock::time_point tp =
        boost::chrono::steady_clock::now() + boost::chrono::milliseconds(nMillis);
    boost::unique_lock<boost::mutex> lock(*pmutexShutdownWatchdog);
    if (pthreadShutdownWatchdog && !fShutdownWatchdogDisarmed)
    {
        if (tp > tpShutdownWatchdog)
        {
            tpShutdownWatchdog = tp;
            pcondShutdownWatchdog->notify_all();
        }
        return;
    }
    // A watchdog disarmed earlier has been joined; like the mutex, its object is
    // never freed, so no caller can be left holding a deleted one.
    fShutdownWatchdogDisarmed = false;
    tpShutdownWatchdog = tp;
    pthreadShutdownWatchdog = new boost::thread(ThreadShutdownWatchdog);
}

// Stops the watchdog and joins it, so it does not outlive a clean shutdown.
static void DisarmShutdownWatchdog()
{
    boost::thread* pthread;
    {
        boost::unique_lock<boost::mutex> lock(*pmutexShutdownWatchdog);
        if (!pthreadShutdownWatchdog || fShutdownWatchdogDisarmed)
            return;
        fShutdownWatchdogDisarmed = true;
        pcondShutdownWatchdog->notify_all();
        pthread = pthreadShutdownWatchdog;
    }
    pthread->join();
}

bool ShutdownStopThreads(int64_t nTimeoutMillis, bool fCallerStopped)
{
    static bool fDone = false;
    static bool fResult = true;
    if (fDone)
        return fResult;
    fDone = true;

    // Before anything that can block, the log lines below included.
    ArmShutdownWatchdog(nTimeoutMillis + SHUTDOWN_FORCED_FLUSH_TIMEOUT_MS);

    // The calling thread is not renamed: in the daemon it is the main thread, and
    // scripts that wait for the process name to disappear must not see it vanish
    // while shutdown is still flushing.
    // A process that never locked the data directory started no threads, and its
    // lines would land in the debug.log of the node that holds the lock.
    if (fInitDataDirLocked)
        printf("Shutdown: requested\n");
    nShutdownStartMillis = GetTimeMillis();

    fRequestShutdown = true;
    fShutdown = true;
    nTransactionsUpdated++;

    // Wake the threads that a flag alone doesn't reach. StopNode() also logs, and
    // an instance that never started the node has no connection threads to wake.
    StopRPCThreads();
    if (fInitNodeStarted)
        StopNode();
    SecureMsgSignalShutdown();

    size_t nThreads = CoreThreadCount();
    std::vector<std::string> vStragglers;
    fResult = JoinCoreThreads(nTimeoutMillis, vStragglers);
    if (fResult)
    {
        if (fCallerStopped)
            DisarmShutdownWatchdog();
        if (fInitDataDirLocked)
            printf("Shutdown: all %d threads stopped in %d ms\n", (int)nThreads, (int)(GetTimeMillis() - nShutdownStartMillis));
    }
    else
    {
        printf("Shutdown: %d threads did not stop within %d s: %s\n", (int)vStragglers.size(),
               (int)(nTimeoutMillis / 1000), boost::algorithm::join(vStragglers, ", ").c_str());
    }
    return fResult;
}

static void RemovePidFile()
{
    boost::system::error_code ec;
    boost::filesystem::remove(GetPidFile(), ec);
    if (ec)
        printf("Shutdown: could not remove the pid file: %s\n", ec.message().c_str());
}

void ShutdownFinish(bool fClean)
{
    static bool fDone = false;
    if (fDone)
        return;
    fDone = true;

    if (!fClean)
    {
        // The flush gets its full time even when the threads used the whole deadline.
        ArmShutdownWatchdog(SHUTDOWN_FORCED_FLUSH_TIMEOUT_MS);
        printf("Shutdown: flushing; bounded to %d s\n", (int)(SHUTDOWN_FORCED_FLUSH_TIMEOUT_MS / 1000));
    }

    if (fInitNodeStarted)
        DumpAddresses();
    // On the forced path a secure-messaging thread may still be running, so its DB
    // stays open (LevelDB writes through) and only smsg.ini is saved.
    SecureMsgShutdown(fClean);
    if (fInitDataDirLocked)
        bitdb.Flush(false);

    if (!fClean)
    {
        // A thread is still running and may use anything below, so flush what
        // can be flushed and leave without freeing anything or running static
        // destructors. LevelDB writes each record through as it goes and BDB
        // opens with recovery, so this keeps as much as a normal exit does.
        if (fInitDataDirLocked)
        {
            bitdb.Flush(true);
            RemovePidFile();
        }
        printf("Pinkcoin exited (forced)\n\n");
        fflush(stdout);
        fflush(stderr);
        std::_Exit(0);
    }

    // Every core thread has stopped: nothing can use what is closed and freed here.
    if (fInitWalletLoaded)
        UnregisterWallet(pwalletMain);
    if (fInitStakeDBLoaded)
        UnregisterWallet(pstakeDB);
    if (fInitBlockIndexLoaded)
        CTxDB().Close();
    if (fInitDataDirLocked)
        bitdb.Flush(true);
    delete pwalletMain;
    pwalletMain = NULL;
    delete pstakeDB;
    pstakeDB = NULL;
    if (fInitDataDirLocked)
        RemovePidFile();
#ifdef WIN32
    // Bound the rest of the teardown (Qt, static destructors) on Windows.
    NewThread(ExitTimeout, NULL);
#endif
    if (fInitDataDirLocked)
        printf("Pinkcoin exited\n\n");
}

void Shutdown(void* parg)
{
    ShutdownFinish(ShutdownStopThreads());
}

//
// Signal handlers are very limited in what they are allowed to do, so:
//
void DetectShutdownThread(boost::thread_group* threadGroup)
{
    while (fRequestShutdown == false)
        MilliSleep(200);
    threadGroup->interrupt_all();
}

void HandleSIGTERM(int)
{
    fRequestShutdown = true;
}

void HandleSIGHUP(int)
{
    fReopenDebugLog = true;
}

#if defined(WIN32) && !defined(QT_GUI)
// Ctrl-C, Ctrl-Break, closing the console window, logoff and system shutdown. The
// handler runs on its own thread: request the shutdown and wait here, because
// returning lets Windows end the process at once. The main thread runs the ordered
// shutdown and ends the process.
static BOOL WINAPI HandleConsoleCtrl(DWORD dwCtrlType)
{
    fRequestShutdown = true;
    Sleep(INFINITE);
    return TRUE;
}
#endif





//////////////////////////////////////////////////////////////////////////////
//
// Start
//
#if !defined(QT_GUI)
bool AppInit(int argc, char* argv[])
{
    boost::thread_group threadGroup;
    bool fRet = false;
    try
    {
        //
        // Parameters
        //
        // If Qt is used, parameters/bitcoin.conf are parsed in qt/bitcoin.cpp's main()
        ParseParameters(argc, argv);
        if (!boost::filesystem::is_directory(GetDataDir(false)))
        {
            fprintf(stderr, "Error: Specified directory does not exist\n");
            return false;
        }
        ReadConfigFile(mapArgs, mapMultiArgs);

        if (mapArgs.count("-?") || mapArgs.count("--help"))
        {
            // First part of help message is specific to bitcoind / RPC client
            std::string strUsage = _("Pinkcoin version") + " " + FormatFullVersion() + "\n\n" +
                _("Usage:") + "\n" +
                  "  pinkcoind [options]                     " + "\n" +
                  "  pinkcoind [options] <command> [params]  " + _("Send command to -server or pinkcoind") + "\n" +
                  "  pinkcoind [options] help                " + _("List commands") + "\n" +
                  "  pinkcoind [options] help <command>      " + _("Get help for a command") + "\n";

            strUsage += "\n" + HelpMessage();

            fprintf(stdout, "%s", strUsage.c_str());
            return false;
        }

        // Command-line RPC
        for (int i = 1; i < argc; i++)
            if (!IsSwitchChar(argv[i][0]) && !boost::algorithm::istarts_with(argv[i], "pinkcoin:"))
                fCommandLine = true;

        if (fCommandLine)
        {
            int ret = CommandLineRPC(argc, argv);
            exit(ret);
        }

        fRet = AppInit2(threadGroup);
    }
    catch (std::exception& e) {
        PrintException(&e, "AppInit()");
    } catch (...) {
        PrintException(NULL, "AppInit()");
    }
    if (fRet && fForkedParent)
        return true; // -daemon: the forked child runs the node

    // The main thread owns shutdown: wait for a shutdown request, then stop and
    // join every thread here.
    while (fRet && !fRequestShutdown && !fShutdown)
        MilliSleep(200);
    // A shutdown requested during startup (SIGTERM while the block index loads)
    // is not a failure. Read it before Shutdown(), which sets the flag itself.
    bool fShutdownRequested = fRequestShutdown;
    Shutdown(NULL);
    threadGroup.interrupt_all();
    threadGroup.join_all();
    return fRet || fShutdownRequested;
}

extern void noui_connect();
int main(int argc, char* argv[])
{
    bool fRet = false;

    // Connect bitcoind signal handlers
    noui_connect();

    fRet = AppInit(argc, argv);

    // AppInit() now returns after a normal shutdown too, not only on failure
    // or in the -daemon parent.
    return fRet ? 0 : 1;
}
#endif

bool static InitError(const std::string &str)
{
    uiInterface.ThreadSafeMessageBox(str, _("Pinkcoin"), CClientUIInterface::OK | CClientUIInterface::MODAL);
    return false;
}

bool static InitWarning(const std::string &str)
{
    uiInterface.ThreadSafeMessageBox(str, _("Pinkcoin"), CClientUIInterface::OK | CClientUIInterface::ICON_EXCLAMATION | CClientUIInterface::MODAL);
    return true;
}


bool static Bind(const CService &addr, bool fError = true) {
    if (IsLimited(addr))
        return false;
    std::string strError;
    if (!BindListenPort(addr, strError)) {
        if (fError)
            return InitError(strError);
        return false;
    }
    return true;
}

// Core-specific options shared between UI and daemon
std::string HelpMessage()
{
    string strUsage = _("Options:") + "\n" +
        "  -?                     " + _("This help message") + "\n" +
        "  -conf=<file>           " + _("Specify configuration file (default: pinkconf.txt)") + "\n" +
        "  -pid=<file>            " + _("Specify pid file (default: pinkcoind.pid)") + "\n" +
        "  -datadir=<dir>         " + _("Specify data directory") + "\n" +
        "  -wallet=<file>         " + _("Specify wallet file within data directory (default: wallet.dat") + "\n" +
        "  -dbcache=<n>           " + _("Set database cache size in megabytes (default: 25)") + "\n" +
        "  -dblogsize=<n>         " + _("Set database disk log size in megabytes (default: 100)") + "\n" +
        "  -timeout=<n>           " + _("Specify connection timeout in milliseconds (default: 5000)") + "\n" +
        "  -proxy=<ip:port>       " + _("Connect through socks proxy") + "\n" +
        "  -socks=<n>             " + _("Select the version of socks proxy to use (4-5, default: 5)") + "\n" +
        "  -tor=<ip:port>         " + _("Use proxy to reach tor hidden services (default: same as -proxy)") + "\n"
        "  -dns                   " + _("Allow DNS lookups for -addnode, -seednode and -connect") + "\n" +
        "  -port=<port>           " + _("Listen for connections on <port> (default: 9134 or testnet: 19134)") + "\n" +
        "  -maxconnections=<n>    " + _("Maintain at most <n> connections to peers (default: 125)") + "\n" +
        "  -maxoutboundconnections=<n>    " + _("Maximum amount of outbound connections (default: 32)") + "\n" +
        "  -addnode=<ip>          " + _("Add a node to connect to and attempt to keep the connection open") + "\n" +
        "  -connect=<ip>          " + _("Connect only to the specified node(s)") + "\n" +
        "  -seednode=<ip>         " + _("Connect to a node to retrieve peer addresses, and disconnect") + "\n" +
        "  -externalip=<ip>       " + _("Specify your own public address") + "\n" +
        "  -onlynet=<net>         " + _("Only connect to nodes in network <net> (IPv4, IPv6 or Tor)") + "\n" +
        "  -discover              " + _("Discover own IP address (default: 1 when listening and no -externalip)") + "\n" +
        "  -listen                " + _("Accept connections from outside (default: 1 if no -proxy or -connect)") + "\n" +
        "  -bind=<addr>           " + _("Bind to given address. Use [host]:port notation for IPv6") + "\n" +
        "  -dnsseed               " + _("Query for peer addresses via DNS lookup, if low on addresses (default: 1 unless -connect)") + "\n" +
        "  -forcednsseed          " + _("Always query for peer addresses via DNS lookup (default: 0)") + "\n" +
        "  -staking               " + _("Stake your coins to support network and gain reward (default: 1)") + "\n" +
        "  -minstakepeers=<n>     " + _("Minimum number of connected peers before staking starts (default: 7)") + "\n" +
        "  -synctime              " + _("Sync time with other nodes. Disable if time on your system is precise e.g. syncing with NTP (default: 1)") + "\n" +
        "  -checkpoint=<n>,<hash> " + _("Refuse any block other than <hash> at height <n>") + "\n" +
        "  -cppolicy              " + _("Sync checkpoints policy (default: strict)") + "\n" +
        "  -banscore=<n>          " + _("Threshold for disconnecting misbehaving peers (default: 100)") + "\n" +
        "  -bantime=<n>           " + _("Number of seconds to keep misbehaving peers from reconnecting (default: 86400)") + "\n" +
        "  -maxreceivebuffer=<n>  " + _("Maximum per-connection receive buffer, <n>*1000 bytes (default: 5000)") + "\n" +
        "  -maxsendbuffer=<n>     " + _("Maximum per-connection send buffer, <n>*1000 bytes (default: 1000)") + "\n" +
#ifdef USE_UPNP
#if USE_UPNP
        "  -upnp                  " + _("Use UPnP to map the listening port (default: 1 when listening)") + "\n" +
#else
        "  -upnp                  " + _("Use UPnP to map the listening port (default: 0)") + "\n" +
#endif
#endif
        "  -detachdb              " + _("Detach block and address databases. Increases shutdown time (default: 0)") + "\n" +
        "  -paytxfee=<amt>        " + _("Fee per KB to add to transactions you send") + "\n" +
        "  -mininput=<amt>        " + _("When creating transactions, ignore inputs with value less than this (default: 0.01)") + "\n" +
#ifdef QT_GUI
        "  -server                " + _("Accept command line and JSON-RPC commands") + "\n" +
#endif
#if !defined(WIN32) && !defined(QT_GUI)
        "  -daemon                " + _("Run in the background as a daemon and accept commands") + "\n" +
#endif
        "  -testnet               " + _("Use the test network") + "\n" +
        "  -debug                 " + _("Output extra debugging information. Implies all other -debug* options") + "\n" +
        "  -debugnet              " + _("Output extra network debugging information") + "\n" +
        "  -logtimestamps         " + _("Prepend debug output with timestamp") + "\n" +
        "  -shrinkdebugfile       " + _("Shrink debug.log file on client startup (default: 1 when no -debug)") + "\n" +
        "  -printtoconsole        " + _("Send trace/debug info to console instead of debug.log file") + "\n" +
#ifdef WIN32
        "  -printtodebugger       " + _("Send trace/debug info to debugger") + "\n" +
#endif
        "  -rpcuser=<user>        " + _("Username for JSON-RPC connections") + "\n" +
        "  -rpcpassword=<pw>      " + _("Password for JSON-RPC connections") + "\n" +
        "  -rpcport=<port>        " + _("Listen for JSON-RPC connections on <port> (default: 9135 or testnet: 19135)") + "\n" +
        "  -rpcallowip=<ip>       " + _("Allow JSON-RPC connections from specified IP address") + "\n" +
        "  -rpcconnect=<ip>       " + _("Send commands to node running on <ip> (default: 127.0.0.1)") + "\n" +
        "  -blocknotify=<cmd>     " + _("Execute command when the best block changes (%s in cmd is replaced by block hash)") + "\n" +
        "  -walletnotify=<cmd>    " + _("Execute command when a wallet transaction changes (%s in cmd is replaced by TxID)") + "\n" +
        "  -confchange            " + _("Require a confirmations for change (default: 0)") + "\n" +
        "  -alertnotify=<cmd>     " + _("Execute command when a relevant alert is received (%s in cmd is replaced by message)") + "\n" +
        "  -upgradewallet         " + _("Upgrade wallet to latest format") + "\n" +
        "  -keypool=<n>           " + _("Set key pool size to <n> (default: 100)") + "\n" +
        "  -rescan                " + _("Rescan the block chain for missing wallet transactions") + "\n" +
        "  -salvagewallet         " + _("Attempt to recover private keys from a corrupt wallet.dat") + "\n" +
        "  -startfrom=<n>         " + _("Resync blockchain from a specific block number") +
        "  -checkblocks=<n>       " + _("How many blocks to check at startup (default: 500, 0 = all)") + "\n" +
        "  -checklevel=<n>        " + _("How thorough the block verification is (0-6, default: 1)") + "\n" +
        "  -loadblock=<file>      " + _("Imports blocks from external blk000?.dat file") + "\n" +

        "\n" + _("Block creation options:") + "\n" +
        "  -blockminsize=<n>      "   + _("Set minimum block size in bytes (default: 0)") + "\n" +
        "  -blockmaxsize=<n>      "   + _("Set maximum block size in bytes (default: 250000)") + "\n" +
        "  -blockprioritysize=<n> "   + _("Set maximum size of high-priority/low-fee transactions in bytes (default: 27000)") + "\n" +

        "\n" + _("SSL options: (see the Bitcoin Wiki for SSL setup instructions)") + "\n" +
        "  -rpcssl                                  " + _("Use OpenSSL (https) for JSON-RPC connections") + "\n" +
        "  -rpcsslcertificatechainfile=<file.cert>  " + _("Server certificate file (default: server.cert)") + "\n" +
        "  -rpcsslprivatekeyfile=<file.pem>         " + _("Server private key (default: server.pem)") + "\n" +
        "  -rpcsslciphers=<ciphers>                 " + _("Acceptable ciphers (default: TLSv1+HIGH:!SSLv2:!aNULL:!eNULL:!AH:!3DES:@STRENGTH)") + "\n" +

        "\n" + _("Secure messaging options:") + "\n" +
        "  -smsg                                    " + _("Enables/Disables secure messaging. (default: false)") + "\n" +
        "  -debugsmsg                               " + _("Log extra debug messages.") + "\n" +
        "  -smsgscanchain                           " + _("Scan the block chain for public key addresses on startup.") + "\n" +

        "\n" + _("NTP Time options:") + "\n" +
        "  -usentp                                  " + _("Use NTP to set internal time offset (Enabled by default. Disable with -usentp=0)") + "\n" +
        "  -ntpserver=<*.pool.ntp.org>              " + _("Use specific geographic NTP pool. See https://www.pool.ntp.org/zone/@") + "\n";

    return strUsage;
}

/** Sanity checks
 *  Ensure that Bitcoin is running in a usable environment with all
 *  necessary library support.
 */
bool InitSanityCheck(void)
{
    if(!ECC_InitSanityCheck()) {
        InitError("OpenSSL appears to lack support for elliptic curve cryptography. For more "
                  "information, visit https://en.bitcoin.it/wiki/OpenSSL_and_EC_Libraries");
        return false;
    }

    // TODO: remaining sanity checks, see #4081

    return true;
}

/** Initialize bitcoin.
 *  @pre Parameters should be parsed and config file should be read.
 */
// Init checks this between stages: a shutdown requested while init runs (SIGTERM,
// or a stop) ends init there, and the caller runs the ordered shutdown for the
// stages that ran.
static bool InitShutdownRequested(const char* pszStage)
{
    if (!fRequestShutdown)
        return false;
    printf("Shutdown requested during init (%s)\n", pszStage);
    return true;
}

bool AppInit2(boost::thread_group& threadGroup)
{
    // ********************************************************* Step 1: setup
#ifdef _MSC_VER
    // Turn off Microsoft heap dump noise
    _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_WARN, CreateFileA("NUL", GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, 0));
#endif
#if _MSC_VER >= 1400
    // Disable confusing "helpful" text message on abort, Ctrl-C
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
#ifdef WIN32
    // Enable Data Execution Prevention (DEP)
    // Minimum supported OS versions: WinXP SP3, WinVista >= SP1, Win Server 2008
    // A failure is non-critical and needs no further attention!
#ifndef PROCESS_DEP_ENABLE
// We define this here, because GCCs winbase.h limits this to _WIN32_WINNT >= 0x0601 (Windows 7),
// which is not correct. Can be removed, when GCCs winbase.h is fixed!
#define PROCESS_DEP_ENABLE 0x00000001
#endif
    typedef BOOL (WINAPI *PSETPROCDEPPOL)(DWORD);
    PSETPROCDEPPOL setProcDEPPol = (PSETPROCDEPPOL)GetProcAddress(GetModuleHandleA("Kernel32.dll"), "SetProcessDEPPolicy");
    if (setProcDEPPol != NULL) setProcDEPPol(PROCESS_DEP_ENABLE);
#endif
#ifndef WIN32
    umask(077);

    // Clean shutdown on SIGTERM
    struct sigaction sa;
    sa.sa_handler = HandleSIGTERM;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    // Reopen debug.log on SIGHUP
    struct sigaction sa_hup;
    sa_hup.sa_handler = HandleSIGHUP;
    sigemptyset(&sa_hup.sa_mask);
    sa_hup.sa_flags = 0;
    sigaction(SIGHUP, &sa_hup, NULL);
#endif
#if defined(WIN32) && !defined(QT_GUI)
    SetConsoleCtrlHandler(HandleConsoleCtrl, TRUE);
#endif

    // ********************************************************* Step 2: parameter interactions

    nNodeLifespan = GetArg("-addrlifespan", 7);
    fUseFastIndex = GetBoolArg("-fastindex", true);

    // Parses the -checkpoint options, which CheckHardened enforces.
    Checkpoints::GetCheckpointsFromConfig();

    CheckpointsMode = Checkpoints::STRICT;
    std::string strCpMode = GetArg("-cppolicy", "strict");

    if(strCpMode == "strict")
        CheckpointsMode = Checkpoints::STRICT;

    if(strCpMode == "advisory")
        CheckpointsMode = Checkpoints::ADVISORY;

    if(strCpMode == "permissive")
        CheckpointsMode = Checkpoints::PERMISSIVE;

    nDerivationMethodIndex = 0;

    fTestNet = GetBoolArg("-testnet");

    if (mapArgs.count("-bind")) {
        // when specifying an explicit binding address, you want to listen on it
        // even when -connect or -proxy is specified
        SoftSetBoolArg("-listen", true);
    }

    if (mapArgs.count("-connect") && mapMultiArgs["-connect"].size() > 0) {
        // when only connecting to trusted nodes, do not seed via DNS, or listen by default
        SoftSetBoolArg("-dnsseed", false);
        SoftSetBoolArg("-listen", false);
    }

    if (mapArgs.count("-proxy")) {
        // to protect privacy, do not listen by default if a proxy server is specified
        SoftSetBoolArg("-listen", false);
    }

    if (!GetBoolArg("-listen", true)) {
        // do not map ports or try to retrieve public IP when not listening (pointless)
        SoftSetBoolArg("-upnp", false);
        SoftSetBoolArg("-discover", false);
    }

    if (mapArgs.count("-externalip")) {
        // if an explicit public IP is specified, do not try to find others
        SoftSetBoolArg("-discover", false);
    }

    if (GetBoolArg("-salvagewallet")) {
        // Rewrite just private keys: rescan to find transactions
        SoftSetBoolArg("-rescan", true);
    }

    // ********************************************************* Step 3: parameter-to-internal-flags

    fDebug = GetBoolArg("-debug");

    // -debug implies fDebug*
    if (fDebug)
    {
        fDebugNet  = true;
        fDebugSmsg = true;
    } else
    {
        fDebugNet  = GetBoolArg("-debugnet");
        fDebugSmsg = GetBoolArg("-debugsmsg");
    }

    bitdb.SetDetach(GetBoolArg("-detachdb", false));

#if !defined(WIN32) && !defined(QT_GUI)
    fDaemon = GetBoolArg("-daemon");
#else
    fDaemon = false;
#endif

    if (fDaemon)
        fServer = true;
    else
        fServer = GetBoolArg("-server");

    /* force fServer when running without GUI */
#if !defined(QT_GUI)
    fServer = true;
#endif
    fPrintToConsole = GetBoolArg("-printtoconsole");
    fPrintToDebugger = GetBoolArg("-printtodebugger");
    fLogTimestamps = GetBoolArg("-logtimestamps");

    if (mapArgs.count("-timeout"))
    {
        int nNewTimeout = GetArg("-timeout", 5000);
        if (nNewTimeout > 0 && nNewTimeout < 600000)
            nConnectTimeout = nNewTimeout;
    }

    if (mapArgs.count("-paytxfee"))
    {
        if (!ParseMoney(mapArgs["-paytxfee"], nTransactionFee))
            return InitError(strprintf(_("Invalid amount for -paytxfee=<amount>: '%s'"), mapArgs["-paytxfee"].c_str()));
        if (nTransactionFee > 0.25 * COIN)
            InitWarning(_("Warning: -paytxfee is set very high! This is the transaction fee you will pay if you send a transaction."));
    }

    fConfChange = GetBoolArg("-confchange", false);

    if (mapArgs.count("-mininput"))
    {
        if (!ParseMoney(mapArgs["-mininput"], nMinimumInputValue))
            return InitError(strprintf(_("Invalid amount for -mininput=<amount>: '%s'"), mapArgs["-mininput"].c_str()));
    }

    // ********************************************************* Step 4: application initialization: dir lock, daemonize, pidfile, debug log
    // Sanity check
    if (!InitSanityCheck())
        return InitError(_("Initialization sanity check failed. Pinkcoin is shutting down."));

    std::string strDataDir = GetDataDir().string();
    std::string strWalletFileName = GetArg("-wallet", "wallet.dat");
    std::string strStakeDBFileName = GetArg("-stakedb", "stake.dat");

    // strWalletFileName must be a plain filename without a directory
    if (strWalletFileName != boost::filesystem::path(strWalletFileName).stem().string() + boost::filesystem::path(strWalletFileName).extension().string())
        return InitError(strprintf(_("Wallet %s resides outside data directory %s."), strWalletFileName.c_str(), strDataDir.c_str()));

    // strStakeDBFileName must be a plain filename without a directory
    if (strStakeDBFileName != boost::filesystem::path(strStakeDBFileName).stem().string() + boost::filesystem::path(strStakeDBFileName).extension().string())
        return InitError(strprintf(_("DB %s resides outside data directory %s."), strStakeDBFileName.c_str(), strDataDir.c_str()));

    // Make sure only a single Bitcoin process is using the data directory.
    boost::filesystem::path pathLockFile = GetDataDir() / ".lock";
    FILE* file = fopen(pathLockFile.string().c_str(), "a"); // empty lock file; created if it doesn't exist.
    if (file) fclose(file);
    static boost::interprocess::file_lock lock(pathLockFile.string().c_str());
    if (!lock.try_lock())
        return InitError(strprintf(_("Cannot obtain a lock on data directory %s.  Pinkcoin is probably already running."), strDataDir.c_str()));

#if !defined(WIN32) && !defined(QT_GUI)
    if (fDaemon)
    {
        // A lock is not inherited across fork(): the lock above only checks that no
        // node runs here. Release it, fork, and take it in the child, which keeps it
        // for the life of the node. Only a child that holds the lock writes the pid
        // file, so it always names the running node.
        lock.unlock();

        // Daemonize
        pid_t pid = fork();
        if (pid < 0)
        {
            fprintf(stderr, "Error: fork() returned %d errno %d\n", pid, errno);
            return false;
        }
        if (pid > 0)
        {
            fForkedParent = true;
            return true;
        }

        pid_t sid = setsid();
        if (sid < 0)
            fprintf(stderr, "Error: setsid() returned %d errno %d\n", sid, errno);

        if (!lock.try_lock())
            return InitError(strprintf(_("Cannot obtain a lock on data directory %s.  Pinkcoin is probably already running."), strDataDir.c_str()));
        CreatePidFile(GetPidFile(), getpid());
    }
#endif
    fInitDataDirLocked = true;

    // Started after the -daemon fork, so a forked child's thread group only
    // holds threads that exist in the child.
    threadGroup.create_thread(boost::bind(&DetectShutdownThread, &threadGroup));

    if (GetBoolArg("-shrinkdebugfile", !fDebug))
        ShrinkDebugFile();
    printf("\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n");
    printf("Pinkcoin version %s (%s)\n", FormatFullVersion().c_str(), CLIENT_DATE.c_str());
    printf("Using OpenSSL version %s\n", SSLeay_version(SSLEAY_VERSION));
    printf("Using BerkeleyDB version %s\n", DbEnv::version(0, 0, 0));
    if (!fLogTimestamps)
        printf("Startup time: %s\n", DateTimeStrFormat("%x %H:%M:%S", GetTime()).c_str());
    printf("Default data directory %s\n", GetDefaultDataDir().string().c_str());
    printf("Used data directory %s\n", strDataDir.c_str());
    std::ostringstream strErrors;

    if (fDaemon)
        fprintf(stdout, "Pinkcoin server starting\n");

    int64_t nStart;

    // ********************************************************* Step 5: verify database integrity

    uiInterface.InitMessage(_("Verifying database integrity..."));

    if (!bitdb.Open(GetDataDir()))
    {
        string msg = strprintf(_("Error initializing database environment %s!"
                                 " To recover, BACKUP THAT DIRECTORY, then remove"
                                 " everything from it except for wallet.dat."), strDataDir.c_str());
        return InitError(msg);
    }

    if (GetBoolArg("-salvagewallet"))
    {
        // Recover readable keypairs:
        if (!CWalletDB::Recover(bitdb, strWalletFileName, true))
            return false;
    }

    if (boost::filesystem::exists(GetDataDir() / strWalletFileName))
    {
        CDBEnv::VerifyResult r = bitdb.Verify(strWalletFileName, CWalletDB::Recover);
        if (r == CDBEnv::RECOVER_OK)
        {
            string msg = strprintf(_("Warning: wallet.dat corrupt, data salvaged!"
                                     " Original wallet.dat saved as wallet.{timestamp}.bak in %s; if"
                                     " your balance or transactions are incorrect you should"
                                     " restore from a backup."), strDataDir.c_str());
            uiInterface.ThreadSafeMessageBox(msg, _("Pinkcoin"), CClientUIInterface::OK | CClientUIInterface::ICON_EXCLAMATION | CClientUIInterface::MODAL);
        }
        if (r == CDBEnv::RECOVER_FAIL)
            return InitError(_("wallet.dat corrupt, salvage failed"));
    }

    if (boost::filesystem::exists(GetDataDir() / strStakeDBFileName))
    {
        CDBEnv::VerifyResult r = bitdb.Verify(strStakeDBFileName, CStakeDB::Recover);
        if (r == CDBEnv::RECOVER_OK)
        {
            string msg = strprintf(_("Warning: stake.dat corrupt, data salvaged!"
                                     " Original stake.dat saved as stake.{timestamp}.bak in %s;"), strDataDir.c_str());
            uiInterface.ThreadSafeMessageBox(msg, _("Pinkcoin"), CClientUIInterface::OK | CClientUIInterface::ICON_EXCLAMATION | CClientUIInterface::MODAL);
        }
        if (r == CDBEnv::RECOVER_FAIL)
            return InitError(_("wallet.dat corrupt, salvage failed"));
    }

    // ********************************************************* Step 6: network initialization

    int nSocksVersion = GetArg("-socks", 5);

    if (nSocksVersion != 4 && nSocksVersion != 5)
        return InitError(strprintf(_("Unknown -socks proxy version requested: %i"), nSocksVersion));

    if (mapArgs.count("-onlynet")) {
        std::set<enum Network> nets;
        BOOST_FOREACH(std::string snet, mapMultiArgs["-onlynet"]) {
            enum Network net = ParseNetwork(snet);
            if (net == NET_UNROUTABLE)
                return InitError(strprintf(_("Unknown network specified in -onlynet: '%s'"), snet.c_str()));
            nets.insert(net);
        }
        for (int n = 0; n < NET_MAX; n++) {
            enum Network net = (enum Network)n;
            if (!nets.count(net))
                SetLimited(net);
        }
    }

    CService addrProxy;
    bool fProxy = false;
    if (mapArgs.count("-proxy")) {
        addrProxy = CService(mapArgs["-proxy"], 9050);
        if (!addrProxy.IsValid())
            return InitError(strprintf(_("Invalid -proxy address: '%s'"), mapArgs["-proxy"].c_str()));

        if (!IsLimited(NET_IPV4))
            SetProxy(NET_IPV4, addrProxy, nSocksVersion);
        if (nSocksVersion > 4) {
            if (!IsLimited(NET_IPV6))
                SetProxy(NET_IPV6, addrProxy, nSocksVersion);
            SetNameProxy(addrProxy, nSocksVersion);
        }
        fProxy = true;
    }

    // -tor can override normal proxy, -notor disables tor entirely
    if (!(mapArgs.count("-tor") && mapArgs["-tor"] == "0") && (fProxy || mapArgs.count("-tor"))) {
        CService addrOnion;
        if (!mapArgs.count("-tor"))
            addrOnion = addrProxy;
        else
            addrOnion = CService(mapArgs["-tor"], 9050);
        if (!addrOnion.IsValid())
            return InitError(strprintf(_("Invalid -tor address: '%s'"), mapArgs["-tor"].c_str()));
        SetProxy(NET_TOR, addrOnion, 5);
        SetReachable(NET_TOR);
    }

    // see Step 2: parameter interactions for more information about these
    fNoListen = !GetBoolArg("-listen", true);
    fDiscover = GetBoolArg("-discover", true);
    fNameLookup = GetBoolArg("-dns", true);
#ifdef USE_UPNP
    fUseUPnP = GetBoolArg("-upnp", USE_UPNP);
#endif

    bool fBound = false;
    if (!fNoListen)
    {
        std::string strError;
        if (mapArgs.count("-bind")) {
            BOOST_FOREACH(std::string strBind, mapMultiArgs["-bind"]) {
                CService addrBind;
                if (!Lookup(strBind.c_str(), addrBind, GetListenPort(), false))
                    return InitError(strprintf(_("Cannot resolve -bind address: '%s'"), strBind.c_str()));
                fBound |= Bind(addrBind);
            }
        } else {
            struct in_addr inaddr_any;
            inaddr_any.s_addr = INADDR_ANY;
            if (!IsLimited(NET_IPV6))
                fBound |= Bind(CService(in6addr_any, GetListenPort()), false);
            if (!IsLimited(NET_IPV4))
                fBound |= Bind(CService(inaddr_any, GetListenPort()), !fBound);
        }
        if (!fBound)
            return InitError(_("Failed to listen on any port. Use -listen=0 if you want this."));
    }

    if (mapArgs.count("-externalip"))
    {
        BOOST_FOREACH(string strAddr, mapMultiArgs["-externalip"]) {
            CService addrLocal(strAddr, GetListenPort(), fNameLookup);
            if (!addrLocal.IsValid())
                return InitError(strprintf(_("Cannot resolve -externalip address: '%s'"), strAddr.c_str()));
            AddLocal(CService(strAddr, GetListenPort(), fNameLookup), LOCAL_MANUAL);
        }
    }

    if (mapArgs.count("-reservebalance")) // ppcoin: reserve balance amount
    {
        if (!ParseMoney(mapArgs["-reservebalance"], nReserveBalance))
        {
            InitError(_("Invalid amount for -reservebalance=<amount>"));
            return false;
        }
    }

    bool targetFPOS = false;
    if (nSplitThreshold == 200000 && nCombineThreshold == 100000)
        targetFPOS = true;


    int64_t valSplitThreshold;
    int64_t valCombineThreshold;

    valSplitThreshold = GetArg("-splitthreshold", nSplitThreshold);
    valCombineThreshold = GetArg("-combinethreshold", nCombineThreshold);

    if (!targetFPOS)
    {
        if (valSplitThreshold >= valCombineThreshold)
        {
            nSplitThreshold = valSplitThreshold;
            nCombineThreshold = valCombineThreshold;
        } else {
            InitError(_("Split threshold must be more than the combine threshold; Combined threshold must be half the split threshold or less."));
        }
    }

    if (mapArgs.count("-checkpointkey")) // ppcoin: checkpoint master priv key
    {
        if (!Checkpoints::SetCheckpointPrivKey(GetArg("-checkpointkey", "")))
            InitError(_("Unable to sign checkpoint, wrong checkpointkey?\n"));
    }

    BOOST_FOREACH(string strDest, mapMultiArgs["-seednode"])
        AddOneShot(strDest);

    // ********************************************************* Step 7: set adjusted time from NTP

    if (GetBoolArg("-usentp", true))
    {
        uiInterface.InitMessage(_("Starting NTP sync thread..."));
        printf("Starting NTP sync thread...\n");
        // The pool name lives as long as the thread, which may outlast this scope.
        StartCoreThread("ntp", ThreadNTPUpdateEntry, new std::string(mapArgs["-ntpserver"]));
    }

    // ********************************************************* Step 8: load blockchain

    if (!bitdb.Open(GetDataDir()))
    {
        string msg = strprintf(_("Error initializing database environment %s!"
                                 " To recover, BACKUP THAT DIRECTORY, then remove"
                                 " everything from it except for wallet.dat."), strDataDir.c_str());
        return InitError(msg);
    }

    if (GetBoolArg("-loadblockindextest"))
    {
        CTxDB txdb("r");
        txdb.LoadBlockIndex();
        PrintBlockTree();
        // Like the print-only options below, this ends init on purpose.
        StartShutdown();
        return false;
    }

    uiInterface.InitMessage(_("Loading block index..."));
    printf("Loading block index...\n");
    nStart = GetTimeMillis();
    if (!LoadBlockIndex())
        return InitError(_("Error loading blkindex.dat"));
    fInitBlockIndexLoaded = true;


    // as LoadBlockIndex can take several minutes, it's possible the user
    // requested to kill bitcoin-qt during the last operation. If so, exit.
    // As the program has not fully started yet, Shutdown() is possibly overkill.
    if (fRequestShutdown)
    {
        printf("Shutdown requested. Exiting.\n");
        return false;
    }
    printf(" block index %15" PRId64 "ms\n", GetTimeMillis() - nStart);

    // The print-only options end init on purpose: request the stop, so the process
    // exits 0 as after any requested stop.
    if (GetBoolArg("-printblockindex") || GetBoolArg("-printblocktree"))
    {
        PrintBlockTree();
        StartShutdown();
        return false;
    }

    if (mapArgs.count("-printblock"))
    {
        string strMatch = mapArgs["-printblock"];
        int nFound = 0;
        for (map<uint256, CBlockIndex*>::iterator mi = mapBlockIndex.begin(); mi != mapBlockIndex.end(); ++mi)
        {
            uint256 hash = (*mi).first;
            if (strncmp(hash.ToString().c_str(), strMatch.c_str(), strMatch.size()) == 0)
            {
                CBlockIndex* pindex = (*mi).second;
                CBlock block;
                block.ReadFromDisk(pindex);
                block.BuildMerkleTree();
                block.print();
                printf("\n");
                nFound++;
            }
        }
        if (nFound == 0)
            printf("No blocks matching %s were found\n", strMatch.c_str());
        StartShutdown();
        return false;
    }

    // ********************************************************* Step 9: load wallet

    uiInterface.InitMessage(_("Loading wallet..."));
    printf("Loading wallet...\n");
    nStart = GetTimeMillis();
    bool fFirstRun = true;
    bool fFirstStakeOut = true;
    pwalletMain = new CWallet(strWalletFileName);
    DBErrors nLoadWalletRet = pwalletMain->LoadWallet(fFirstRun);
    if (nLoadWalletRet != DB_LOAD_OK)
    {
        if (nLoadWalletRet == DB_CORRUPT)
            strErrors << _("Error loading wallet.dat: Wallet corrupted") << "\n";
        else if (nLoadWalletRet == DB_NONCRITICAL_ERROR)
        {
            string msg(_("Warning: error reading wallet.dat! All keys read correctly, but transaction data"
                         " or address book entries might be missing or incorrect."));
            uiInterface.ThreadSafeMessageBox(msg, _("Pinkcoin"), CClientUIInterface::OK | CClientUIInterface::ICON_EXCLAMATION | CClientUIInterface::MODAL);
        }
        else if (nLoadWalletRet == DB_TOO_NEW)
            strErrors << _("Error loading wallet.dat: Wallet requires newer version of Pinkcoin") << "\n";
        else if (nLoadWalletRet == DB_NEED_REWRITE)
        {
            strErrors << _("Wallet needed to be rewritten: restart Pinkcoin to complete") << "\n";
            printf("%s", strErrors.str().c_str());
            return InitError(strErrors.str());
        }
        else
            strErrors << _("Error loading wallet.dat") << "\n";
    }

    pstakeDB = new CWallet(strStakeDBFileName);

    SDBErrors nLoadStakeDBRet = pstakeDB->LoadStakeDB(fFirstStakeOut);
    if (nLoadStakeDBRet != SDB_LOAD_OK)
    {
        if (nLoadStakeDBRet == SDB_CORRUPT)
            strErrors << _("Error loading stake.dat: StakeDB corrupted") << "\n";
        else if (nLoadStakeDBRet == SDB_NONCRITICAL_ERROR)
        {
            string msg(_("Warning: error reading stake.dat! Side-stake entries might be missing or incorrect."));
            uiInterface.ThreadSafeMessageBox(msg, _("Pinkcoin"), CClientUIInterface::OK | CClientUIInterface::ICON_EXCLAMATION | CClientUIInterface::MODAL);
        }
        else if (nLoadStakeDBRet == SDB_TOO_NEW)
            strErrors << _("Error loading stake.dat: StakeDB requires newer version of Pinkcoin") << "\n";
        else if (nLoadStakeDBRet == SDB_NEED_REWRITE)
        {
            strErrors << _("StakeDB needed to be rewritten: restart Pinkcoin to complete") << "\n";
            printf("%s", strErrors.str().c_str());
            return InitError(strErrors.str());
        }
        else
            strErrors << _("Error loading stake.dat") << "\n";
    }

    if (GetBoolArg("-upgradewallet", fFirstRun))
    {
        int nMaxVersion = GetArg("-upgradewallet", 0);
        if (nMaxVersion == 0) // the -upgradewallet without argument case
        {
            printf("Performing wallet upgrade to %i\n", FEATURE_LATEST);
            nMaxVersion = CLIENT_VERSION;
            pwalletMain->SetMinVersion(FEATURE_LATEST); // permanently upgrade the wallet immediately
        }
        else
            printf("Allowing wallet upgrade up to %i\n", nMaxVersion);
        if (nMaxVersion < pwalletMain->GetVersion())
            strErrors << _("Cannot downgrade wallet") << "\n";
        pwalletMain->SetMaxVersion(nMaxVersion);
    }

    if (fFirstRun)
    {
        // Create new keyUser and set as default key
        RandAddSeedPerfmon();

        CPubKey newDefaultKey;
        if (pwalletMain->GetKeyFromPool(newDefaultKey, false)) {
            pwalletMain->SetDefaultKey(newDefaultKey);
            if (!pwalletMain->SetAddressBookName(pwalletMain->vchDefaultKey.GetID(), ""))
                strErrors << _("Cannot write default address") << "\n";
        }
    }

    printf("%s", strErrors.str().c_str());
    printf(" wallet      %15" PRId64 "ms\n", GetTimeMillis() - nStart);

    RegisterWallet(pwalletMain);
    fInitWalletLoaded = true;
    RegisterWallet(pstakeDB);
    fInitStakeDBLoaded = true;

    CBlockIndex *pindexRescan = pindexBest;
    if (GetBoolArg("-rescan"))
        pindexRescan = pindexGenesisBlock;
    else
    {
        CWalletDB walletdb(strWalletFileName);
        CBlockLocator locator;
        if (walletdb.ReadBestBlock(locator))
            pindexRescan = locator.GetBlockIndex();
    }
    if (pindexBest != pindexRescan && pindexBest && pindexRescan && pindexBest->nHeight > pindexRescan->nHeight)
    {
        uiInterface.InitMessage(_("Rescanning..."));
        printf("Rescanning last %i blocks (from block %i)...\n", pindexBest->nHeight - pindexRescan->nHeight, pindexRescan->nHeight);
        nStart = GetTimeMillis();
        pwalletMain->ScanForWalletTransactions(pindexRescan, true);
        printf(" rescan      %15" PRId64 "ms\n", GetTimeMillis() - nStart);
    }

    if (InitShutdownRequested("wallet loaded"))
        return false;

    // ********************************************************* Step 10: import blocks

    if (mapArgs.count("-loadblock"))
    {
        uiInterface.InitMessage(_("Importing blockchain data file."));

        BOOST_FOREACH(string strFile, mapMultiArgs["-loadblock"])
        {
            FILE *file = fopen(strFile.c_str(), "rb");
            if (file)
                LoadExternalBlockFile(file);
        }
        // -loadblock imports and then stops, through the ordered shutdown.
        printf("Import finished, shutting down (-loadblock)\n");
        StartShutdown();
        return false;
    }

    boost::filesystem::path pathBootstrap = GetDataDir() / "bootstrap.dat";
    if (boost::filesystem::exists(pathBootstrap)) {
        uiInterface.InitMessage(_("Importing bootstrap blockchain data file."));

        FILE *file = fopen(pathBootstrap.string().c_str(), "rb");
        if (file) {
            boost::filesystem::path pathBootstrapOld = GetDataDir() / "bootstrap.dat.old";
            LoadExternalBlockFile(file);
            RenameOver(pathBootstrap, pathBootstrapOld);
        }
    }

    // ********************************************************* Step 11: load peers

    uiInterface.InitMessage(_("Loading addresses..."));
    printf("Loading addresses...\n");
    nStart = GetTimeMillis();

    {
        CAddrDB adb;
        if (!adb.Read(addrman))
            printf("Invalid or missing peers.dat; recreating\n");
    }

    printf("Loaded %i addresses from peers.dat  %" PRId64 "ms\n",
           addrman.size(), GetTimeMillis() - nStart);
    
    
    // ********************************************************* Step 11.1: startup secure messaging
    
    if (fSmsg || GetBoolArg("-smsg"))
    {
        SecureMsgStart(GetBoolArg("-smsgscanchain"));
        printf("{SMSG} Status: Enabled\n");
    } else {
        printf("{SMSG} Status: Disabled\n");
    }
    
    // ********************************************************* Step 12: start node
    
    if (!CheckDiskSpace())
        return false;

    RandAddSeedPerfmon();

    //// debug print
    printf("mapBlockIndex.size() = %" PRIszu "\n",   mapBlockIndex.size());
    printf("nBestHeight = %d\n",            nBestHeight);
    printf("setKeyPool.size() = %" PRIszu "\n",      pwalletMain->setKeyPool.size());
    printf("mapWallet.size() = %" PRIszu "\n",       pwalletMain->mapWallet.size());
    printf("mapAddressBook.size() = %" PRIszu "\n",  pwalletMain->mapAddressBook.size());

    if (InitShutdownRequested("before starting the node"))
        return false;

    if (!StartCoreThread("net-start", StartNode, NULL))
        InitError(_("Error: could not start node"));
    else
        fInitNodeStarted = true;

    if (InitShutdownRequested("before starting RPC"))
        return false;

    if (fServer)
        StartCoreThread("rpc-listener", ThreadRPCServer, NULL);

    // ********************************************************* Step 13: finished

    uiInterface.InitMessage(_("Done loading"));
    printf("Done loading\n");

    if (!strErrors.str().empty())
        return InitError(strErrors.str());

     // Add wallet transactions that aren't already in a block to mapTransactions
    pwalletMain->ReacceptWalletTransactions();

#ifdef PINK2_SHUTDOWN_TEST_HOOKS
    // Test builds only: a notification command, started the way -walletnotify,
    // -blocknotify and -alertnotify start theirs.
    if (mapArgs.count("-shutdownnotifytest"))
        StartNotifyCommand(GetArg("-shutdownnotifytest", ""));
    // Test builds only: a registered thread that ignores fShutdown, to exercise
    // the shutdown backstop.
    if (GetBoolArg("-shutdownstragglertest"))
        StartCoreThread("test-straggler", ThreadShutdownStragglerTest, NULL);
    if (GetBoolArg("-shutdownstragglerlocktest"))
        StartCoreThread("test-straggler-lock", ThreadShutdownStragglerLockTest, NULL);
    if (GetBoolArg("-shutdownloglocktest"))
        StartCoreThread("test-loglock", ThreadShutdownLogLockTest, NULL);
#endif

    // The daemon's main thread returns to AppInit(), which waits for a shutdown
    // request; the GUI's returns to its event loop.
    return true;
}
