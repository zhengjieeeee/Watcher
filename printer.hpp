#pragma once

#include <iostream>
#include <iomanip>
#include <sstream>
#include <string>
#include <thread>
#include <atomic>
#include <chrono>
#include <io.h>
#include <fcntl.h>
#include "MemoryWatcher.hpp"
#include "LinkWatcher.hpp"

class Printer
{
public:
    Printer(DWORD pid, const std::wstring& processName = L"", DWORD intervalMs = 500)
        : m_pid(pid)
        , m_processName(processName)
        , m_intervalMs(intervalMs)
        , m_memWatcher(pid)
        , m_linkWatcher(pid)
    {
        // 设置 stdout 为 Unicode 模式，确保宽字符正确输出到控制台
        _setmode(_fileno(stdout), _O_U16TEXT);
    }

    ~Printer()
    {
        Stop();
        // 如果当前实例是自己，清理全局指针
        if (s_current == this)
            s_current = nullptr;
    }

    Printer(const Printer&) = delete;
    Printer& operator=(const Printer&) = delete;

    void Start()
    {
        if (m_running) return;

        // 一次性清屏: 消除命令行本身和之前的 [info] 残留
        FullClearScreen();

        // 注册自身为当前活跃实例
        s_current = this;
        m_consoleHandler = SetConsoleCtrlHandler(OnConsoleEvent, TRUE);

        m_running = true;
        m_thread = std::thread(&Printer::Run, this);
    }

    void Stop()
    {
        if (!m_running) return;

        m_running = false;
        if (m_thread.joinable())
            m_thread.join();

        // 注销控制台事件处理器
        if (m_consoleHandler)
        {
            SetConsoleCtrlHandler(OnConsoleEvent, FALSE);
            m_consoleHandler = FALSE;
        }

        if (s_current == this)
            s_current = nullptr;
    }

private:
    static constexpr int LINE_W = 62;   // 整体行宽

    // ====================================================================
    // 后台线程
    // ====================================================================
    void Run()
    {
        while (m_running)
        {
            PrintSnapshot();
            std::this_thread::sleep_for(std::chrono::milliseconds(m_intervalMs));
        }
    }

    // ====================================================================
    // 采集 + 打印一帧
    // ====================================================================
    void PrintSnapshot()
    {
        BeginFrame();

        SIZE_T   memBytes = m_memWatcher.GetMemoryUsage();
        double   cpuPct   = m_memWatcher.GetCpuUsagePercent();
        DWORD    threads  = m_memWatcher.GetThreadCount();
        DWORD    handles  = m_memWatcher.GetHandleCount();
        FILETIME ftCreate;
        bool     hasTime  = m_memWatcher.GetStartTime(ftCreate);
        auto     links    = m_linkWatcher.GetConnections();
        // auto     files    = m_linkWatcher.GetOpenFiles();   // TODO: 打开文件

        PrintInfoBox(memBytes, cpuPct, threads, handles, hasTime ? &ftCreate : nullptr);
        // PrintOpenFiles(files);                              // TODO: 打开文件
        PrintConnections(links);

        EndFrame();
    }

    // ====================================================================
    // 进程信息框 (与连接表用分隔线隔开)
    // ====================================================================
    void PrintInfoBox(SIZE_T memBytes, double cpuPct, DWORD threads, DWORD handles,
                      const FILETIME* pCreate)
    {
        const std::wstring name   = m_processName.empty()
                                        ? L"(unknown)" : m_processName;
        const std::wstring memStr = FormatBytes(memBytes);

        // 标题: 进程名 + PID
        std::wcout << L"  " << name << L"  (PID: " << m_pid << L")\n";

        // 上框线
        std::wcout << L"  " << L' ' << HLine(LINE_W - 2) << L'\n';

        // 资源行: 内存 + CPU
        std::wostringstream cpuStr;
        cpuStr << std::fixed << std::setprecision(1) << cpuPct << L'%';
        std::wcout << L"  " << L' '
                   << L"Memory:  " << std::setw(10) << std::left << memStr
                   << L"CPU: " << cpuStr.str() << L'\n';

        // 资源行: 线程数 + 句柄数
        std::wcout << L"  " << L' '
                   << L"Threads: " << std::setw(6) << std::left << threads
                   << L"Handles: " << handles << L'\n';

        // 启动时间
        if (pCreate)
            std::wcout << L"  " << L' '
                       << L"Started: " << FormatFileTime(*pCreate) << L'\n';

        // 运行时长
        if (pCreate)
            std::wcout << L"  " << L' '
                       << L"Running: " << FormatDuration(*pCreate) << L'\n';

        // 下框线
        std::wcout << L"  " << L' ' << HLine(LINE_W - 2) << L'\n';
    }

    // // ====================================================================
    // // 打开文件列表 (在连接表上方)  -- TODO: 先注释, 后续启用
    // // ====================================================================
    // void PrintOpenFiles(const std::vector<std::wstring>& files)
    // {
    //     if (files.empty()) return;
    //     std::wcout << L"  [Open Files]\n";
    //     for (const auto& f : files)
    //         std::wcout << L"    " << f << L'\n';
    //     std::wcout << L'\n';
    // }

    // ====================================================================
    // 连接列表
    // ====================================================================
    void PrintConnections(const std::vector<LinkInfo>& links)
    {
        if (links.empty())
        {
            std::wcout << L"  (no connections)\n\n";
            return;
        }

        const int W_TYPE   = 6;
        const int W_LOCAL  = 21;
        const int W_REMOTE = 21;
        const int W_INFO   = 14;
        const int W_SENT   = 10;
        const int W_RECV   = 10;
        const int W_RETX   = 8;

        // 表头
        std::wcout << L"  "
                   << std::setw(W_TYPE)  << std::left << L"Type"   << L"  "
                   << std::setw(W_LOCAL) << std::left << L"Local"  << L"  "
                   << std::setw(W_REMOTE)<< std::left << L"Remote" << L"  "
                   << std::setw(W_INFO)  << std::left << L"State"  << L"  "
                   << std::setw(W_SENT)  << std::left << L"Sent"   << L"  "
                   << std::setw(W_RECV)  << std::left << L"Recv"   << L"  "
                   << std::setw(W_RETX)  << std::left << L"Retrans"
                   << L'\n';

        // 分隔线
        std::wcout << L"  "
                   << Sep(W_TYPE)  << L"  "
                   << Sep(W_LOCAL) << L"  "
                   << Sep(W_REMOTE)<< L"  "
                   << Sep(W_INFO)  << L"  "
                   << Sep(W_SENT)  << L"  "
                   << Sep(W_RECV)  << L"  "
                   << Sep(W_RETX)  << L'\n';

        for (const auto& link : links)
            PrintLink(link, W_TYPE, W_LOCAL, W_REMOTE, W_INFO, W_SENT, W_RECV, W_RETX);

        std::wcout << L'\n' << std::flush;
    }

    void PrintLink(const LinkInfo& link,
                   int W_TYPE, int W_LOCAL, int W_REMOTE, int W_INFO,
                   int W_SENT, int W_RECV, int W_RETX)
    {
        std::wcout << L"  "
                   << std::setw(W_TYPE) << std::left
                   << LinkTypeStr(link.type) << L"  ";

        switch (link.type)
        {
        case LinkType::TCP:
            std::wcout << std::setw(W_LOCAL)  << std::left
                           << Endpoint(link.localAddr, link.localPort) << L"  "
                       << std::setw(W_REMOTE) << std::left
                           << Endpoint(link.remoteAddr, link.remotePort) << L"  "
                       << std::setw(W_INFO)  << std::left << link.tcpState << L"  "
                       << std::setw(W_SENT)  << std::left << FormatBytes64(link.ioSent) << L"  "
                       << std::setw(W_RECV)  << std::left << FormatBytes64(link.ioRecv) << L"  "
                       << std::setw(W_RETX)  << std::left << link.retransPkts;
            break;

        case LinkType::UDP:
            std::wcout << std::setw(W_LOCAL)  << std::left
                           << Endpoint(link.localAddr, link.localPort) << L"  "
                       << std::setw(W_REMOTE) << std::left << L"*:*" << L"  "
                       << std::setw(W_INFO)  << std::left << L"-" << L"  "
                       << std::setw(W_SENT)  << std::left << L"-" << L"  "
                       << std::setw(W_RECV)  << std::left << L"-" << L"  "
                       << std::setw(W_RETX)  << std::left << L"-";
            break;

        case LinkType::SERIAL:
            std::wcout << std::setw(W_LOCAL)  << std::left << L"-" << L"  "
                       << std::setw(W_REMOTE) << std::left << L"-" << L"  "
                       << std::setw(W_INFO)  << std::left << link.serialPort << L"  "
                       << std::setw(W_SENT)  << std::left
                           << (link.hasSerialIo ? FormatBytes64(link.ioSent) : L"-") << L"  "
                       << std::setw(W_RECV)  << std::left
                           << (link.hasSerialIo ? FormatBytes64(link.ioRecv) : L"-") << L"  "
                       << std::setw(W_RETX)  << std::left << L"-";
            break;
        }

        std::wcout << L'\n';
    }

    // ====================================================================
    // 工具
    // ====================================================================
    // 仅 Start 时调用一次: 彻底清除命令行残留
    static void FullClearScreen()
    {
        HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
        if (!hOut || hOut == INVALID_HANDLE_VALUE) return;

        CONSOLE_SCREEN_BUFFER_INFO csbi;
        if (!GetConsoleScreenBufferInfo(hOut, &csbi)) return;

        COORD topLeft = {0, 0};
        DWORD written;
        DWORD size = csbi.dwSize.X * csbi.dwSize.Y;

        FillConsoleOutputCharacterW(hOut, L' ', size, topLeft, &written);
        FillConsoleOutputAttribute(hOut, csbi.wAttributes, size, topLeft, &written);
        SetConsoleCursorPosition(hOut, topLeft);
    }

    // 帧首: 光标归零, 不清屏, 直接用新内容覆盖旧内容
    static void BeginFrame()
    {
        HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
        if (!hOut || hOut == INVALID_HANDLE_VALUE) return;
        SetConsoleCursorPosition(hOut, {0, 0});
    }

    // 帧尾: flush wcout 后, 把当前光标到缓冲区末尾的残留旧内容擦掉
    static void EndFrame()
    {
        std::wcout << std::flush;

        HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
        if (!hOut || hOut == INVALID_HANDLE_VALUE) return;

        CONSOLE_SCREEN_BUFFER_INFO csbi;
        if (!GetConsoleScreenBufferInfo(hOut, &csbi)) return;

        COORD pos = csbi.dwCursorPosition;
        DWORD total = csbi.dwSize.X * csbi.dwSize.Y;
        DWORD used  = pos.Y * csbi.dwSize.X + pos.X;

        if (used < total)
        {
            DWORD remaining = total - used;
            DWORD written;
            FillConsoleOutputCharacterW(hOut, L' ', remaining, pos, &written);
            FillConsoleOutputAttribute(hOut, csbi.wAttributes, remaining, pos, &written);
        }
    }

    static std::wstring LinkTypeStr(LinkType t)
    {
        switch (t)
        {
        case LinkType::TCP:    return L"TCP";
        case LinkType::UDP:    return L"UDP";
        case LinkType::SERIAL: return L"SERIAL";
        default:               return L"?";
        }
    }

    static std::wstring Endpoint(const std::wstring& ip, uint16_t port)
    {
        return ip + L":" + std::to_wstring(port);
    }

    static std::wstring FormatBytes64(ULONG64 bytes)
    {
        if (bytes == 0)
            return L"0 B";

        std::wostringstream oss;
        oss << std::fixed << std::setprecision(1);

        if (bytes < 1024ULL)
            oss << bytes << L" B";
        else if (bytes < 1024ULL * 1024)
            oss << (bytes / 1024.0) << L" KB";
        else if (bytes < 1024ULL * 1024 * 1024)
            oss << (bytes / (1024.0 * 1024)) << L" MB";
        else
            oss << (bytes / (1024.0 * 1024 * 1024)) << L" GB";

        return oss.str();
    }

    static std::wstring FormatBytes(SIZE_T bytes)
    {
        std::wostringstream oss;
        oss << std::fixed << std::setprecision(2);

        if (bytes < 1024ULL)
            oss << bytes << L" B";
        else if (bytes < 1024ULL * 1024)
            oss << (bytes / 1024.0)  << L" KB";
        else if (bytes < 1024ULL * 1024 * 1024)
            oss << (bytes / (1024.0 * 1024)) << L" MB";
        else
            oss << (bytes / (1024.0 * 1024 * 1024)) << L" GB";

        return oss.str();
    }

    static std::wstring FormatFileTime(const FILETIME& ft)
    {
        SYSTEMTIME st;
        FileTimeToSystemTime(&ft, &st);
        std::wostringstream oss;
        oss << std::setfill(L'0')
            << std::setw(4) << st.wYear  << L'-'
            << std::setw(2) << st.wMonth << L'-'
            << std::setw(2) << st.wDay   << L' '
            << std::setw(2) << st.wHour  << L':'
            << std::setw(2) << st.wMinute<< L':'
            << std::setw(2) << st.wSecond;
        return oss.str();
    }

    static std::wstring FormatDuration(const FILETIME& ftCreate)
    {
        FILETIME ftNow;
        GetSystemTimeAsFileTime(&ftNow);

        ULARGE_INTEGER ulC, ulN;
        ulC.LowPart  = ftCreate.dwLowDateTime;
        ulC.HighPart = ftCreate.dwHighDateTime;
        ulN.LowPart  = ftNow.dwLowDateTime;
        ulN.HighPart = ftNow.dwHighDateTime;

        // 100 ns 单位 → 秒
        ULONGLONG elapsed = (ulN.QuadPart - ulC.QuadPart) / 10000000ULL;

        DWORD days  = (DWORD)(elapsed / 86400);
        DWORD hours = (DWORD)((elapsed % 86400) / 3600);
        DWORD mins  = (DWORD)((elapsed % 3600) / 60);
        DWORD secs  = (DWORD)(elapsed % 60);

        std::wostringstream oss;
        if (days > 0)
            oss << days << L"d ";
        oss << std::setfill(L'0')
            << std::setw(2) << hours << L"h "
            << std::setw(2) << mins  << L"m "
            << std::setw(2) << secs  << L"s";
        return oss.str();
    }

    static std::wstring Truncate(const std::wstring& s, size_t maxW)
    {
        if (s.size() <= maxW) return s;
        return s.substr(0, maxW - 2) + L"..";
    }

    static std::wstring HLine(int n)
    {
        return std::wstring(n, L'─');
    }

    static std::wstring Sep(int n)
    {
        return std::wstring(n, L'─');
    }

    // ====================================================================
    // 控制台关闭事件 (点 X / Ctrl+C 时触发)
    // 运行在系统回调线程上, 不能调用 join(), 所以只设标志位让工作线程自行退出
    // ====================================================================
    static BOOL WINAPI OnConsoleEvent(DWORD ctrlType)
    {
        if (ctrlType == CTRL_CLOSE_EVENT ||
            ctrlType == CTRL_C_EVENT   ||
            ctrlType == CTRL_BREAK_EVENT)
        {
            if (s_current && s_current->m_running)
            {
                s_current->m_running = false;              // 通知线程退出
                Sleep(s_current->m_intervalMs + 500);      // 等线程走完当前循环
            }
            return TRUE;
        }
        return FALSE;
    }

private:
    DWORD              m_pid;
    std::wstring       m_processName;
    DWORD              m_intervalMs;
    std::atomic<bool>  m_running{false};
    std::thread        m_thread;
    BOOL               m_consoleHandler = FALSE;
    MemoryWatcher      m_memWatcher;
    LinkWatcher        m_linkWatcher;

    static inline Printer* s_current = nullptr;
};
