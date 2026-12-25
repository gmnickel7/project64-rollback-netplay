// Loaded into the server under test by the leaderboard soak test
// (LD_PRELOAD, Linux only). The server program itself is the real one; this
// only changes what the system tells it:
//  - the clock can be moved, so ten minutes or an hour pass at once;
//  - every finished fsync of the journal is noted with the file's size, so
//    the test can undo what a power cut would have lost;
//  - an fsync can be made slow, and the disk can be made to look full.
// The test sets these through a small shared file named in
// NETPLAY_SOAK_CONTROL (see SHIM_CONTROL in NetplayScoreSoakTest.cpp).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

struct SHIM_CONTROL
{
    volatile int64_t ClockOffsetMs;
    volatile int64_t SyncedSize;
    volatile int32_t FsyncDelayUs;
    volatile int32_t DiskLooksFull;
};

static SHIM_CONTROL * Control()
{
    static SHIM_CONTROL * Shared = nullptr;
    static bool Tried = false;
    if (!Tried)
    {
        Tried = true;
        const char * Path = getenv("NETPLAY_SOAK_CONTROL");
        int Fd = Path != nullptr ? open(Path, O_RDWR) : -1;
        if (Fd >= 0)
        {
            void * Mapped = mmap(nullptr, sizeof(SHIM_CONTROL), PROT_READ | PROT_WRITE, MAP_SHARED, Fd, 0);
            Shared = Mapped != MAP_FAILED ? (SHIM_CONTROL *)Mapped : nullptr;
            close(Fd);
        }
    }
    return Shared;
}

extern "C" int clock_gettime(clockid_t Clock, struct timespec * Out) noexcept
{
    int Result = (int)syscall(SYS_clock_gettime, Clock, Out);
    SHIM_CONTROL * Shared = Clock == CLOCK_REALTIME ? Control() : nullptr;
    if (Result == 0 && Shared != nullptr)
    {
        int64_t Ns = (int64_t)Out->tv_nsec + (Shared->ClockOffsetMs % 1000) * 1000000;
        Out->tv_sec += (time_t)(Shared->ClockOffsetMs / 1000);
        if (Ns >= 1000000000)
        {
            Ns -= 1000000000;
            Out->tv_sec++;
        }
        else if (Ns < 0)
        {
            Ns += 1000000000;
            Out->tv_sec--;
        }
        Out->tv_nsec = (long)Ns;
    }
    return Result;
}

extern "C" int fsync(int Fd)
{
    SHIM_CONTROL * Shared = Control();
    char Link[64], Path[4096];
    snprintf(Link, sizeof(Link), "/proc/self/fd/%d", Fd);
    ssize_t Got = readlink(Link, Path, sizeof(Path) - 1);
    Path[Got > 0 ? Got : 0] = 0;
    const char Journal[] = "/scores.journal";
    size_t Len = strlen(Path);
    bool IsJournal = Len >= sizeof(Journal) - 1 && strcmp(Path + Len - (sizeof(Journal) - 1), Journal) == 0;
    struct stat Info;
    bool HaveSize = fstat(Fd, &Info) == 0;
    if (Shared != nullptr && IsJournal && Shared->FsyncDelayUs > 0)
    {
        usleep((useconds_t)Shared->FsyncDelayUs);
    }
    int Result = (int)syscall(SYS_fsync, Fd);
    if (Result == 0 && Shared != nullptr && IsJournal && HaveSize)
    {
        Shared->SyncedSize = (int64_t)Info.st_size;
    }
    return Result;
}

extern "C" int statvfs(const char * Path, struct statvfs * Out) noexcept
{
    typedef int (*REAL)(const char *, struct statvfs *);
    static REAL Real = (REAL)dlsym(RTLD_NEXT, "statvfs");
    int Result = Real(Path, Out);
    SHIM_CONTROL * Shared = Control();
    if (Result == 0 && Shared != nullptr && Shared->DiskLooksFull != 0)
    {
        Out->f_bavail = 1;
    }
    return Result;
}
