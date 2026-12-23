// The connect-code server for Rollback N64 netplay (see
// Project64-core/N64System/Netplay/NetplayMatch.h). One small UDP program:
//   ./netplay-server [port] [--data DIR]      (default port 51065)
//   ./netplay-server --check-scores DIR
// Without --data it keeps nothing on disk and only does matchmaking, as it
// always did. With --data DIR it also runs the leaderboard (see
// NetplayScoreServer.h) and keeps DIR/scores.journal, DIR/moderation.txt,
// DIR/ticket.key and DIR/scores.lock. SIGHUP makes it read moderation.txt
// again. --check-scores reads DIR's journal and moderation file, prints a
// summary and exits with 0 when this build can read them, 1 when not; it
// opens nothing for writing, so it is safe next to a running server.
// Build on Linux with build.sh next to this file. The leaderboard is left
// out of the Windows build, which is for local tests of matchmaking.
#include "NetplayMatch.h"
#ifndef _WIN32
#include "NetplayScoreServer.h"
#include <errno.h>
#include <unistd.h>
#endif
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static volatile sig_atomic_t g_Stop = 0;
static volatile sig_atomic_t g_Reload = 0;

static void OnSignal(int)
{
    g_Stop = 1;
}

#ifndef _WIN32
static void OnReload(int)
{
    g_Reload = 1;
}
#endif

static int Usage(const char * Program)
{
    fprintf(stderr, "usage: %s [port] [--data DIR]\n       %s --check-scores DIR\n", Program, Program);
    return 2;
}

int main(int argc, char ** argv)
{
    int Port = NetplayMatch::DefaultPort;
    const char * DataDir = nullptr;
    const char * CheckDir = nullptr;
    bool PortsAreHomes = false;
    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--data") == 0 && i + 1 < argc)
        {
            DataDir = argv[++i];
        }
        else if (strcmp(argv[i], "--check-scores") == 0 && i + 1 < argc)
        {
            CheckDir = argv[++i];
        }
        else if (strcmp(argv[i], "--test-ports-as-homes") == 0)
        {
            // For trying the leaderboard with several apps on one PC: each
            // UDP port counts as its own internet address. Never on the
            // real server: it switches off the two-address rule.
            PortsAreHomes = true;
        }
        else if (argv[i][0] != '-' && i == 1)
        {
            Port = atoi(argv[i]);
        }
        else
        {
            return Usage(argv[0]);
        }
    }
    if (Port <= 0 || Port > 65535)
    {
        return Usage(argv[0]);
    }
#ifdef _WIN32
    if (DataDir != nullptr || CheckDir != nullptr || PortsAreHomes)
    {
        fprintf(stderr, "The leaderboard is not part of the Windows build of this server.\n");
        return 2;
    }
#else
    // The data folder becomes the working folder, and the leaderboard's
    // files are opened by their fixed names inside it. So nothing typed on
    // the command line ever becomes part of a file name.
    const char * Folder = CheckDir != nullptr ? CheckDir : DataDir;
    if (Folder != nullptr && chdir(Folder) != 0)
    {
        fprintf(stderr, "Could not enter the data folder %s: %s\n", Folder, strerror(errno));
        if (CheckDir != nullptr)
        {
            return 1;
        }
        // Matchmaking still runs; the leaderboard stays off
        DataDir = nullptr;
    }
    if (CheckDir != nullptr)
    {
        std::string Summary;
        int Result = NetplayScores::CheckScores(".", Summary);
        fputs(Summary.c_str(), Result == 0 ? stdout : stderr);
        return Result;
    }
#endif
    signal(SIGINT, OnSignal);
    signal(SIGTERM, OnSignal);
    CMatchServer Server;
    if (!Server.Open((uint16_t)Port))
    {
        fprintf(stderr, "Could not open UDP port %d: %s\n", Port, Server.LastError().c_str());
        return 1;
    }
    printf("Rollback N64 connect-code server on UDP port %u (protocol %d)\n", Server.LocalPort(), NetplayMatch::Version);
#ifndef _WIN32
    CScoreServer Scores;
    if (DataDir != nullptr)
    {
        signal(SIGHUP, OnReload);
        Scores.SetPortsAreHomesForTest(PortsAreHomes);
        // A leaderboard that can't start never stops matchmaking; the
        // reason is in the log lines printed below
        bool On = Scores.Open(".");
        Server.SetScores(&Scores);
        printf("Leaderboard %s (data folder %s)\n", On ? "on" : "NOT on", DataDir);
        if (PortsAreHomes)
        {
            printf("TEST MODE: every UDP port counts as its own internet address. Not for a real server.\n");
        }
    }
    else
    {
        // Ignored, so a stray reload request can't end a server without a leaderboard
        signal(SIGHUP, SIG_IGN);
        printf("Leaderboard off (started without --data)\n");
    }
#endif
    fflush(stdout);
    while (!g_Stop)
    {
#ifndef _WIN32
        if (g_Reload)
        {
            g_Reload = 0;
            Scores.ReloadModeration();
        }
#endif
        Server.Poll(100);
        std::vector<std::string> Log = Server.TakeLog();
        for (size_t i = 0; i < Log.size(); i++)
        {
            printf("%s  (%u open lobbies, %u relays)\n", Log[i].c_str(), (unsigned)Server.HostCount(), (unsigned)Server.RelayCount());
        }
        if (!Log.empty())
        {
            fflush(stdout);
        }
    }
#ifndef _WIN32
    Scores.Close(); // writes what is still queued
#endif
    printf("Stopped\n");
    return 0;
}
