#include "worker.h"

#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include "app_state.h"

std::atomic<unsigned long long> g_killCount{0};
HANDLE g_workerStopEvent = nullptr;

// ---------------- Process scanning / killing ----------------

void ForEachProcess(const std::function<void(const PROCESSENTRY32W &)> &visit)
{
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
    {
        return;
    }

    PROCESSENTRY32W process{};
    process.dwSize = sizeof(process);
    if (Process32FirstW(snapshot, &process))
    {
        do
        {
            visit(process);
        } while (Process32NextW(snapshot, &process));
    }

    CloseHandle(snapshot);
}

namespace
{
    constexpr unsigned int kScanIntervalMs = 1000;

    std::vector<DWORD> FindTargetPids(const std::unordered_set<std::wstring> &targets)
    {
        std::vector<DWORD> pids;
        ForEachProcess([&](const PROCESSENTRY32W &process)
                       {
                           if (targets.count(ToLower(process.szExeFile)) != 0)
                           {
                               pids.push_back(process.th32ProcessID);
                           }
                       });
        return pids;
    }

    bool KillProcessByPid(DWORD pid, const std::unordered_set<std::wstring> &targets)
    {
        HANDLE process = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (process == nullptr)
        {
            return false;
        }
        // The PID came from a snapshot and may since have been reused, so check the name on the open handle.
        std::wstring image(UNICODE_STRING_MAX_CHARS, L'\0');
        DWORD size = static_cast<DWORD>(image.size());
        const bool killed = QueryFullProcessImageNameW(process, 0, image.data(), &size) &&
                            targets.count(ToLower(std::filesystem::path(image.substr(0, size)).filename().wstring())) != 0 &&
                            TerminateProcess(process, 1);
        CloseHandle(process);
        return killed;
    }
} // namespace

void WorkerLoop()
{
    // Scan, then sleep one interval; the stop event ends the wait (and the loop) at once.
    do
    {
        std::unordered_set<std::wstring> targets;
        {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            if (g_state.active)
            {
                for (const AppEntry &app : g_state.apps)
                {
                    if (app.enabled)
                    {
                        targets.insert(ToLower(app.name));
                    }
                }
            }
        }

        if (targets.empty())
        {
            continue;
        }

        unsigned int killed = 0;
        for (const DWORD pid : FindTargetPids(targets))
        {
            if (KillProcessByPid(pid, targets))
            {
                ++killed;
            }
        }
        if (killed > 0)
        {
            g_killCount += killed;
            PostMessageW(g_mainWindow, WM_KILLCOUNT, 0, 0);
        }
    } while (WaitForSingleObject(g_workerStopEvent, kScanIntervalMs) == WAIT_TIMEOUT);
}
