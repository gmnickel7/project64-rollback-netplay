#include "Util.h"
#include "StdString.h"
#include "path.h"
#ifdef _WIN32
#include <windows.h>

#include <Tlhelp32.h>
#else
#include <time.h>
#endif

void pjutil::Sleep(uint32_t timeout)
{
#ifdef _WIN32
    ::Sleep(timeout);
#else
    int was_error;
    struct timespec elapsed, tv;
    elapsed.tv_sec = timeout / 1000;
    elapsed.tv_nsec = (timeout % 1000) * 1000000;
    do
    {
        errno = 0;
        tv.tv_sec = elapsed.tv_sec;
        tv.tv_nsec = elapsed.tv_nsec;
        was_error = nanosleep(&tv, &elapsed);
    } while (was_error && (errno == EINTR));
#endif
}

uint32_t pjutil::AtomicExchange(uint32_t * Target, uint32_t Value)
{
#ifdef _WIN32
    return (uint32_t)InterlockedExchange((volatile LONG *)Target, (LONG)Value);
#else
    return __atomic_exchange_n(Target, Value, __ATOMIC_SEQ_CST);
#endif
}

#ifdef _WIN32
namespace
{
struct WindowSearch
{
    DWORD ProcessId;
    bool Found;
};
} // namespace

static BOOL CALLBACK FindVisibleWindow(HWND Window, LPARAM Param)
{
    WindowSearch * Search = (WindowSearch *)Param;
    DWORD ProcessId = 0;
    GetWindowThreadProcessId(Window, &ProcessId);
    if (ProcessId == Search->ProcessId && IsWindowVisible(Window))
    {
        Search->Found = true;
        return FALSE;
    }
    return TRUE;
}

// A copy with no window is a leftover (stuck while closing), unless it is in
// another user's session, whose windows can't be seen from here
static bool HasNoWindow(DWORD ProcessId)
{
    DWORD Session = 0, OwnSession = 0;
    if (!ProcessIdToSessionId(ProcessId, &Session) || !ProcessIdToSessionId(GetCurrentProcessId(), &OwnSession) || Session != OwnSession)
    {
        return false;
    }
    WindowSearch Search = {ProcessId, false};
    EnumWindows(FindVisibleWindow, (LPARAM)&Search);
    return !Search.Found;
}

// Ends a leftover copy without asking. One that is only just closing or
// starting gets a few seconds first. True if the process is gone.
static bool EndLeftover(DWORD ProcessId)
{
    if (!HasNoWindow(ProcessId))
    {
        return false;
    }
    HANDLE Process = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, ProcessId);
    if (Process == nullptr)
    {
        return false;
    }
    bool Gone = WaitForSingleObject(Process, 5 * 1000) == WAIT_OBJECT_0;
    if (!Gone && HasNoWindow(ProcessId) && TerminateProcess(Process, 1))
    {
        Gone = WaitForSingleObject(Process, 30 * 1000) == WAIT_OBJECT_0;
    }
    CloseHandle(Process);
    return Gone;
}

bool pjutil::TerminatedExistingExe()
{
    bool bTerminated = false;
    bool AskedUser = false;
    DWORD pid = GetCurrentProcessId();

    HANDLE nSearch = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (nSearch != INVALID_HANDLE_VALUE)
    {
        PROCESSENTRY32 lppe;

        memset(&lppe, 0, sizeof(PROCESSENTRY32));
        lppe.dwSize = sizeof(PROCESSENTRY32);
        stdstr ModuleName = CPath(CPath::MODULE_FILE).GetNameExtension();

        if (Process32First(nSearch, &lppe))
        {
            do
            {
                if (_wcsicmp(lppe.szExeFile, ModuleName.ToUTF16().c_str()) != 0 ||
                    lppe.th32ProcessID == pid)
                {
                    continue;
                }
                if (EndLeftover(lppe.th32ProcessID))
                {
                    bTerminated = true;
                    continue;
                }
                if (!AskedUser)
                {
                    stdstr_f Message("%s currently running\n\nTerminate PID %d now?", ModuleName.c_str(), lppe.th32ProcessID);
                    stdstr_f Caption("Terminate %s", ModuleName.c_str());

                    AskedUser = true;
                    int res = MessageBox(nullptr, Message.ToUTF16().c_str(), Caption.ToUTF16().c_str(), MB_YESNO | MB_ICONEXCLAMATION);
                    if (res != IDYES)
                    {
                        break;
                    }
                }
                HANDLE hHandle = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, lppe.th32ProcessID);
                if (hHandle != nullptr)
                {
                    if (TerminateProcess(hHandle, 0))
                    {
                        bTerminated = true;
                        WaitForSingleObject(hHandle, 30 * 1000);
                    }
                    else
                    {
                        stdstr_f Message("Failed to terminate PID %d", lppe.th32ProcessID);
                        stdstr_f Caption("Terminate %s failed!", ModuleName.c_str());
                        MessageBox(nullptr, Message.ToUTF16().c_str(), Caption.ToUTF16().c_str(), MB_YESNO | MB_ICONEXCLAMATION);
                    }
                    CloseHandle(hHandle);
                }
            } while (Process32Next(nSearch, &lppe));
        }
        CloseHandle(nSearch);
    }
    return bTerminated;
}
#endif
