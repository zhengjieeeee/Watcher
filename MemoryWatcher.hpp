#pragma once

#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <cstdint>

class MemoryWatcher
{
public:
    explicit MemoryWatcher(DWORD pid)
        : m_pid(pid)
        , m_hProcess(OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid))
    {
    }

    ~MemoryWatcher()
    {
        if (m_hProcess)
            CloseHandle(m_hProcess);
    }

    MemoryWatcher(const MemoryWatcher&) = delete;
    MemoryWatcher& operator=(const MemoryWatcher&) = delete;

    // 内存占用 (字节)
    SIZE_T GetMemoryUsage() const
    {
        if (!m_hProcess) return 0;

        PROCESS_MEMORY_COUNTERS pmc;
        if (GetProcessMemoryInfo(m_hProcess, &pmc, sizeof(pmc)))
            return pmc.WorkingSetSize;

        return 0;
    }

    // 线程数
    DWORD GetThreadCount() const
    {
        DWORD count = 0;
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snapshot == INVALID_HANDLE_VALUE) return 0;

        THREADENTRY32 te32;
        te32.dwSize = sizeof(te32);

        if (Thread32First(snapshot, &te32))
        {
            do
            {
                if (te32.th32OwnerProcessID == m_pid)
                    ++count;
            } while (Thread32Next(snapshot, &te32));
        }

        CloseHandle(snapshot);
        return count;
    }

    // 句柄数
    DWORD GetHandleCount() const
    {
        DWORD count = 0;
        if (GetProcessHandleCount(m_hProcess, &count))
            return count;
        return 0;
    }

    // 进程启动时间 (UTC FILETIME)
    bool GetStartTime(FILETIME& outCreation) const
    {
        FILETIME exit, kernel, user;
        return GetProcessTimes(m_hProcess, &outCreation, &exit, &kernel, &user) != 0;
    }

    // CPU 使用率 (占整机所有核心的百分比, 首次采样返回 0)
    double GetCpuUsagePercent()
    {
        if (!m_hProcess) return 0.0;

        FILETIME creation, exit, kernel, user;
        if (!GetProcessTimes(m_hProcess, &creation, &exit, &kernel, &user))
            return 0.0;

        ULONGLONG procNow = FileTimeToU64(kernel) + FileTimeToU64(user); // 100ns
        DWORD     wallNow = GetTickCount();                              // ms

        double percent = 0.0;
        if (m_hasCpuSample)
        {
            ULONGLONG procDelta = procNow - m_prevProcTime;
            DWORD     wallDelta = wallNow - m_prevWallTime;  // 无符号减法, 49天回绕也正确
            if (wallDelta > 0)
                percent = (double)procDelta * 100.0
                        / ((double)wallDelta * 10000.0 * (double)CpuCount());
        }

        m_prevProcTime = procNow;
        m_prevWallTime = wallNow;
        m_hasCpuSample = true;
        return percent;
    }

    bool IsValid() const
    {
        return m_hProcess != nullptr;
    }

    DWORD GetPid() const
    {
        return m_pid;
    }

private:
    static ULONGLONG FileTimeToU64(const FILETIME& ft)
    {
        return ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    }

    static unsigned CpuCount()
    {
        static unsigned count = []()
        {
            SYSTEM_INFO si;
            GetSystemInfo(&si);
            return si.dwNumberOfProcessors > 0 ? si.dwNumberOfProcessors : 1u;
        }();
        return count;
    }

    DWORD     m_pid;
    HANDLE    m_hProcess;
    ULONGLONG m_prevProcTime = 0;      // 上次采样的 kernel+user 时间 (100ns)
    DWORD     m_prevWallTime = 0;      // 上次采样的墙钟时间 (ms)
    bool      m_hasCpuSample = false;
};
