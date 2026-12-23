#include "stdafx.h"

#include <Project64-core/ProcessGuard.h>
#include <stdio.h>

#ifdef _WIN32
#include <atomic>
#include <signal.h>
#include <windows.h>

static const uint64_t NoLimit = ~0ull;
static const uint32_t CloseGraceSeconds = 30;

static HANDLE g_Changed = nullptr;
static std::atomic<uint64_t> g_EndAt(NoLimit);
static std::atomic<uint64_t> g_CloseAt(NoLimit);
static std::atomic<const char *> g_EndReason(nullptr);
static std::atomic<const char *> g_CloseReason(nullptr);
static std::atomic<HWND> g_MainWindow(nullptr);
static std::atomic<bool> g_Crashed(false);
static char g_LogPath[MAX_PATH * 2] = {0};

// Straight to Windows: the log's own lock may be held by a stuck thread.
// wsprintf allocates nothing (its limit is 1024 characters).
static void WriteLine(const char * Text)
{
    if (g_LogPath[0] == '\0')
    {
        return;
    }
    SYSTEMTIME Now;
    GetSystemTime(&Now);
    char Line[1025];
    int Length = wsprintfA(Line, "%04u-%02u-%02u %02u:%02u:%02u UTC  %s\r\n", Now.wYear, Now.wMonth, Now.wDay, Now.wHour, Now.wMinute, Now.wSecond, Text);
    HANDLE File = CreateFileA(g_LogPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (File != INVALID_HANDLE_VALUE)
    {
        DWORD Written;
        WriteFile(File, Line, (DWORD)Length, &Written, nullptr);
        CloseHandle(File);
    }
}

static bool SetEarlier(std::atomic<uint64_t> & Limit, uint32_t Seconds)
{
    uint64_t At = GetTickCount64() + (uint64_t)Seconds * 1000;
    uint64_t Current = Limit.load();
    while (At < Current)
    {
        if (Limit.compare_exchange_weak(Current, At))
        {
            return true;
        }
    }
    return false;
}

static DWORD WINAPI GuardThread(LPVOID)
{
    for (;;)
    {
        uint64_t Now = GetTickCount64();
        if (Now >= g_EndAt.load())
        {
            const char * Reason = g_EndReason.load();
            char Text[512];
            wsprintfA(Text, "app: still running after its time limit, ended (%s)", Reason != nullptr ? Reason : "no reason given");
            WriteLine(Text);
            TerminateProcess(GetCurrentProcess(), 1);
        }
        if (Now >= g_CloseAt.load())
        {
            g_CloseAt = NoLimit;
            ProcessGuardEndWithin(CloseGraceSeconds, g_CloseReason.load());
            HWND Window = g_MainWindow.load();
            if (Window != nullptr)
            {
                PostMessage(Window, WM_CLOSE, 0, 0);
            }
            continue;
        }
        uint64_t Next = g_EndAt.load() < g_CloseAt.load() ? g_EndAt.load() : g_CloseAt.load();
        uint64_t Wait = Next <= Now ? 0 : Next - Now;
        WaitForSingleObject(g_Changed, Next == NoLimit ? INFINITE : (DWORD)(Wait > 60000 ? 60000 : Wait));
    }
}

// Set the time limit before anything else: the steps after it could get stuck
static bool CrashBegins()
{
    ProcessGuardEndWithin(5, "stuck while crashing");
    return !g_Crashed.exchange(true);
}

static LONG WINAPI OnCrash(EXCEPTION_POINTERS * Info)
{
    if (!CrashBegins())
    {
        Sleep(INFINITE); // another thread is already ending the process
    }
    // Static: a stack overflow leaves little room
    static char Module[MAX_PATH];
    static char Text[MAX_PATH + 200];
    const EXCEPTION_RECORD * Record = Info->ExceptionRecord;
    uintptr_t Address = (uintptr_t)Record->ExceptionAddress;
    uintptr_t Base = 0;
    const char * Name = "no module (generated code?)";
    HMODULE Handle = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)Address, &Handle) &&
        GetModuleFileNameA(Handle, Module, sizeof(Module)) != 0)
    {
        Base = (uintptr_t)Handle;
        const char * Slash = strrchr(Module, '\\');
        Name = Slash != nullptr ? Slash + 1 : Module;
    }
    uint64_t Offset = Address - Base;
    wsprintfA(Text, "app: crashed, code %08lX at %s+%08lX%08lX, thread %lu", Record->ExceptionCode, Name,
              (DWORD)(Offset >> 32), (DWORD)Offset, GetCurrentThreadId());
    WriteLine(Text);
    TerminateProcess(GetCurrentProcess(), Record->ExceptionCode);
    return EXCEPTION_EXECUTE_HANDLER;
}

long ProcessGuardCrash(void * ExceptionPointers)
{
    return OnCrash((EXCEPTION_POINTERS *)ExceptionPointers);
}

static void OnAbort(int)
{
    if (!CrashBegins())
    {
        Sleep(INFINITE);
    }
    WriteLine("app: crashed, abort was called");
    TerminateProcess(GetCurrentProcess(), 3);
}

void ProcessGuardStart()
{
    if (g_Changed != nullptr)
    {
        return;
    }
    // No Windows error box that keeps a crashed copy around until answered
    SetErrorMode(GetErrorMode() | SEM_NOGPFAULTERRORBOX);
    SetUnhandledExceptionFilter(OnCrash);
    signal(SIGABRT, OnAbort);
    g_Changed = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    HANDLE Thread = CreateThread(nullptr, 0, GuardThread, nullptr, 0, nullptr);
    if (Thread != nullptr)
    {
        // The game's threads may run at high priority and spin when stuck
        SetThreadPriority(Thread, THREAD_PRIORITY_TIME_CRITICAL);
        CloseHandle(Thread);
    }
}

void ProcessGuardSetLog(const char * Path)
{
    lstrcpynA(g_LogPath, Path, sizeof(g_LogPath));
}

void ProcessGuardSetMainWindow(void * Window)
{
    g_MainWindow = (HWND)Window;
}

void ProcessGuardEndWithin(uint32_t Seconds, const char * Reason)
{
    if (SetEarlier(g_EndAt, Seconds))
    {
        g_EndReason = Reason;
        SetEvent(g_Changed);
    }
}

void ProcessGuardCloseWithin(uint32_t Seconds, const char * Reason)
{
    if (SetEarlier(g_CloseAt, Seconds))
    {
        g_CloseReason = Reason;
        SetEvent(g_Changed);
    }
}

void ProcessGuardExit(uint32_t ExitCode)
{
    fflush(nullptr);
    TerminateProcess(GetCurrentProcess(), ExitCode);
}
#else
void ProcessGuardStart()
{
}

void ProcessGuardSetLog(const char *)
{
}

void ProcessGuardSetMainWindow(void *)
{
}

void ProcessGuardEndWithin(uint32_t, const char *)
{
}

void ProcessGuardCloseWithin(uint32_t, const char *)
{
}

void ProcessGuardExit(uint32_t ExitCode)
{
    exit((int)ExitCode);
}
#endif
