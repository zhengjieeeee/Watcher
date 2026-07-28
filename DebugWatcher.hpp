#pragma once

#include <windows.h>
#include <psapi.h>
#include <dbghelp.h>

#include <atomic>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if __has_include(<cxxabi.h>)
#include <cxxabi.h>
#endif

#if __has_include(<minidumpapiset.h>)
#include <minidumpapiset.h>
#endif
// 若没有 minidumpapiset.h (MinGW), dbghelp.h 已通过 _dbg_common.h 提供所需类型

// ============================================================================
// DebugWatcher
// 以调试器身份附加到目标进程, 监控未处理异常 (崩溃):
//   - 正常退出 / 手动停止: 报告无异常
//   - 崩溃 (二次机会异常): 报告异常类型 (映射为类 Unix 信号名) + 崩溃栈
//
// 注意:
//   - 附加为调试器后, 若本进程被强杀, 目标进程会被系统一并终止
//   - Windows 没有 SIGKILL/SIGTERM 等价物 (TerminateProcess 不产生异常)
//   - 仅支持 64 位目标进程的栈回溯
// ============================================================================
class DebugWatcher
{
public:
    explicit DebugWatcher(DWORD pid) : m_pid(pid) {}
    ~DebugWatcher() { Stop(); }

    DebugWatcher(const DebugWatcher&) = delete;
    DebugWatcher& operator=(const DebugWatcher&) = delete;

    // 启动调试线程并附加到目标进程, 返回是否附加成功
    bool Start()
    {
        if (m_thread.joinable()) return m_attached;

        m_attachEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!m_attachEvent) return false;

        m_running = true;
        m_thread = std::thread(&DebugWatcher::Run, this);

        // 等调试线程完成附加 (成功或失败都会置位事件)
        WaitForSingleObject(m_attachEvent, 5000);
        return m_attached;
    }

    void Stop()
    {
        m_running = false;
        if (m_thread.joinable())
            m_thread.join();
        if (m_attachEvent)
        {
            CloseHandle(m_attachEvent);
            m_attachEvent = nullptr;
        }
    }

    DWORD AttachError() const { return m_attachError; }
    bool  IsAttached()  const { return m_attached; }
    bool  HasCrashed()  const { return m_crashed; }

    // 设置为 true 后, 崩溃时自动写出 minidump 到 <exe目录>/watcher/ 下
    void SetDumpEnabled(bool enabled) { m_dumpEnabled = enabled; }
    bool              DumpEnabled() const { return m_dumpEnabled; }
    const std::wstring& DumpPath()   const { return m_dumpPath; }
    bool              DumpWritten()  const { return m_dumpWritten; }

    // 监控结束后打印结论 (英文)
    void PrintReport() const
    {
        if (!m_attached)
            return;   // 附加失败已在 Start 后告警, 不做无异常结论

        if (m_crashed)
        {
            std::wcout << L"\n[error]: target process crashed!\n";
            std::wcout << L"  Exception: " << ExceptionName(m_exceptionCode)
                       << L" (code 0x" << Hex(m_exceptionCode, 8)
                       << L") at 0x" << Hex(m_exceptionAddr, 16) << L'\n';

            if (m_exceptionCode == EXCEPTION_ACCESS_VIOLATION)
                std::wcout << L"  Fault:     " << (m_avIsWrite ? L"write" : L"read")
                           << L" access to 0x" << Hex(m_avAddr, 16) << L'\n';

            if (m_frames.empty())
            {
                std::wcout << L"  Stack:     (unavailable)\n";
            }
            else
            {
                std::wcout << L"  Stack trace (most recent call first):\n";
                for (size_t i = 0; i < m_frames.size(); ++i)
                {
                    const auto& f = m_frames[i];
                    std::wcout << L"    #" << std::right
                               << std::setw(2) << std::setfill(L'0') << i
                               << L" 0x" << Hex(f.addr, 16) << L"  " << f.symbol;
                    if (!f.source.empty())
                        std::wcout << L"  (" << f.source << L")";
                    std::wcout << L'\n';
                }
            }

            if (m_dumpWritten && !m_dumpPath.empty())
                std::wcout << L"\n  Minidump:   " << m_dumpPath << L'\n';

            std::wcout << std::flush;
        }
        else if (m_exited)
        {
            std::wcout << L"\n[info]: target process exited (exit code: " << m_exitCode
                       << L"), no exception detected\n" << std::flush;
        }
        else
        {
            std::wcout << L"\n[info]: monitoring stopped by user, no exception detected\n"
                       << std::flush;
        }
    }

private:
    struct Frame
    {
        DWORD64      addr = 0;
        std::wstring symbol;
        std::wstring source;
    };

    // ====================================================================
    // 调试线程主循环 (WaitForDebugEvent 必须在附加线程上调用)
    // ====================================================================
    void Run()
    {
        m_hProcess = OpenProcess(PROCESS_ALL_ACCESS, FALSE, m_pid);
        if (!m_hProcess)
        {
            m_attachError = GetLastError();
            SetEvent(m_attachEvent);
            return;
        }
        if (!DebugActiveProcess(m_pid))
        {
            m_attachError = GetLastError();
            CloseHandle(m_hProcess);
            m_hProcess = nullptr;
            SetEvent(m_attachEvent);
            return;
        }

        m_attached = true;
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
        m_symInit = SymInitialize(m_hProcess, nullptr, TRUE) != FALSE;
        SetEvent(m_attachEvent);

        while (m_running)
        {
            DEBUG_EVENT ev{};
            if (!WaitForDebugEvent(&ev, 100))
                continue;

            DWORD cont = DBG_CONTINUE;
            bool  sessionOver = false;

            switch (ev.dwDebugEventCode)
            {
            case EXCEPTION_DEBUG_EVENT:
                cont = OnException(ev);
                break;

            case EXIT_PROCESS_DEBUG_EVENT:
                m_exited    = true;
                m_exitCode  = ev.u.ExitProcess.dwExitCode;
                sessionOver = true;
                break;

            case CREATE_PROCESS_DEBUG_EVENT:
                if (ev.u.CreateProcessInfo.hFile)
                    CloseHandle(ev.u.CreateProcessInfo.hFile);
                break;

            case LOAD_DLL_DEBUG_EVENT:
                if (ev.u.LoadDll.hFile)
                    CloseHandle(ev.u.LoadDll.hFile);
                break;

            default:
                break;
            }

            ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, cont);
            if (sessionOver) break;
        }

        // 目标还活着 (手动停止) 则分离, 让目标继续运行
        if (!m_exited && WaitForSingleObject(m_hProcess, 0) == WAIT_TIMEOUT)
            DebugActiveProcessStop(m_pid);

        if (m_symInit)
            SymCleanup(m_hProcess);
        CloseHandle(m_hProcess);
        m_hProcess = nullptr;
    }

    // ====================================================================
    // 异常事件处理, 返回 ContinueDebugEvent 用的继续码
    // ====================================================================
    DWORD OnException(const DEBUG_EVENT& ev)
    {
        const auto& rec = ev.u.Exception.ExceptionRecord;

        if (ev.u.Exception.dwFirstChance)
        {
            // 附加后系统注入的初始断点: 放行
            if (rec.ExceptionCode == EXCEPTION_BREAKPOINT && !m_initialBpSeen)
            {
                m_initialBpSeen = true;
                return DBG_CONTINUE;
            }
            // 其他首次异常交给程序自己的异常处理
            return DBG_EXCEPTION_NOT_HANDLED;
        }

        // 二次机会 = 程序没有处理该异常 → 崩溃
        m_crashed       = true;
        m_exceptionCode = rec.ExceptionCode;
        m_exceptionAddr = reinterpret_cast<DWORD64>(rec.ExceptionAddress);

        if (rec.ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
            rec.NumberParameters >= 2)
        {
            m_avIsWrite = rec.ExceptionInformation[0] == 1;
            m_avAddr    = rec.ExceptionInformation[1];
        }

        WriteMinidump(ev);
        CaptureStack(ev.dwThreadId);
        return DBG_EXCEPTION_NOT_HANDLED;   // 让进程按崩溃流程终止
    }

    // ====================================================================
    // 抓取崩溃线程的调用栈 (调试事件期间线程已被系统挂起)
    // ====================================================================
    void CaptureStack(DWORD tid)
    {
        if (!m_symInit) return;

        HANDLE hThread = OpenThread(THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
                                    FALSE, tid);
        if (!hThread) return;

        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_FULL;
        if (!GetThreadContext(hThread, &ctx))
        {
            CloseHandle(hThread);
            return;
        }

        STACKFRAME64 frame{};
        frame.AddrPC.Offset    = ctx.Rip;
        frame.AddrStack.Offset = ctx.Rsp;
        frame.AddrFrame.Offset = ctx.Rbp;
        frame.AddrPC.Mode      = AddrModeFlat;
        frame.AddrStack.Mode   = AddrModeFlat;
        frame.AddrFrame.Mode   = AddrModeFlat;

        for (int i = 0; i < 32; ++i)
        {
            if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, m_hProcess, hThread,
                             &frame, &ctx, nullptr,
                             SymFunctionTableAccess64, SymGetModuleBase64, nullptr))
                break;
            if (frame.AddrPC.Offset == 0)
                break;

            Frame f;
            f.addr = frame.AddrPC.Offset;

            // 符号名 (PDB / 导出表)
            char symBuf[sizeof(SYMBOL_INFO) + 256]{};
            auto* sym = reinterpret_cast<SYMBOL_INFO*>(symBuf);
            sym->SizeOfStruct = sizeof(SYMBOL_INFO);
            sym->MaxNameLen   = 255;
            DWORD64 disp = 0;
            if (SymFromAddr(m_hProcess, f.addr, &disp, sym))
            {
                std::wostringstream oss;
                std::string demangled = Demangle(sym->Name);
                oss << ToWide(demangled.empty() ? sym->Name : demangled.c_str());
                if (disp) oss << L"+0x" << std::hex << std::uppercase << disp;
                f.symbol = oss.str();
            }
            else
            {
                f.symbol = L"<unknown>";
            }

            // 源文件:行号 (需要 PDB)
            IMAGEHLP_LINE64 line{};
            line.SizeOfStruct = sizeof(line);
            DWORD lineDisp = 0;
            if (SymGetLineFromAddr64(m_hProcess, f.addr, &lineDisp, &line))
            {
                std::wostringstream oss;
                oss << ToWide(line.FileName) << L':' << line.LineNumber;
                f.source = oss.str();
            }

            m_frames.push_back(std::move(f));
        }

        CloseHandle(hThread);
    }

    // ====================================================================
    // 写出 minidump (.dmp) 文件, 可用 WinDbg / VS 打开
    // ====================================================================
    void WriteMinidump(const DEBUG_EVENT& ev)
    {
        if (!m_dumpEnabled)
            return;

        // 首次崩溃时自动解析目标 exe 路径, 在其所在目录下创建 watcher\ 子目录
        if (m_dumpPath.empty())
        {
            wchar_t exePath[MAX_PATH]{};
            DWORD len = GetModuleFileNameExW(m_hProcess, nullptr, exePath, MAX_PATH);
            if (len > 0)
            {
                std::wstring fullPath(exePath);
                size_t pos = fullPath.find_last_of(L"\\/");
                if (pos != std::wstring::npos)
                {
                    std::wstring watcherDir = fullPath.substr(0, pos) + L"\\watcher";
                    CreateDirectoryW(watcherDir.c_str(), nullptr);

                    SYSTEMTIME st;
                    GetLocalTime(&st);
                    wchar_t name[64];
                    swprintf(name, 64, L"crash_%lu_%04d%02d%02d_%02d%02d%02d.dmp",
                             m_pid, st.wYear, st.wMonth, st.wDay,
                             st.wHour, st.wMinute, st.wSecond);
                    m_dumpPath = watcherDir + L"\\" + name;
                }
            }
        }

        if (m_dumpPath.empty()) return;

        HANDLE hThread = OpenThread(THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
                                    FALSE, ev.dwThreadId);
        if (!hThread) return;

        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_FULL;
        if (!GetThreadContext(hThread, &ctx))
        {
            CloseHandle(hThread);
            return;
        }

        // 构造 EXCEPTION_POINTERS (需要 mutable 拷贝)
        EXCEPTION_RECORD recCopy = ev.u.Exception.ExceptionRecord;
        EXCEPTION_POINTERS ep{};
        ep.ExceptionRecord = &recCopy;
        ep.ContextRecord   = &ctx;

        HANDLE hFile = CreateFileW(m_dumpPath.c_str(), GENERIC_WRITE, 0, nullptr,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile != INVALID_HANDLE_VALUE)
        {
            MINIDUMP_EXCEPTION_INFORMATION mei{};
            mei.ThreadId          = ev.dwThreadId;
            mei.ExceptionPointers = &ep;
            mei.ClientPointers    = FALSE;

            BOOL ok = MiniDumpWriteDump(m_hProcess, m_pid, hFile,
                                        MiniDumpNormal, &mei, nullptr, nullptr);
            if (ok) m_dumpWritten = true;
            CloseHandle(hFile);
        }

        CloseHandle(hThread);
    }

    // ====================================================================
    // 工具
    // ====================================================================
    static std::wstring ExceptionName(DWORD code)
    {
        switch (code)
        {
        case EXCEPTION_ACCESS_VIOLATION:      return L"SIGSEGV (access violation)";
        case 0xC00000FD: /* stack overflow */ return L"SIGSEGV (stack overflow)";
        case EXCEPTION_ILLEGAL_INSTRUCTION:   return L"SIGILL (illegal instruction)";
        case EXCEPTION_PRIV_INSTRUCTION:      return L"SIGILL (privileged instruction)";
        case EXCEPTION_INT_DIVIDE_BY_ZERO:    return L"SIGFPE (integer divide by zero)";
        case EXCEPTION_INT_OVERFLOW:          return L"SIGFPE (integer overflow)";
        case EXCEPTION_FLT_DIVIDE_BY_ZERO:    return L"SIGFPE (float divide by zero)";
        case EXCEPTION_FLT_OVERFLOW:          return L"SIGFPE (float overflow)";
        case EXCEPTION_FLT_UNDERFLOW:         return L"SIGFPE (float underflow)";
        case EXCEPTION_FLT_INEXACT_RESULT:    return L"SIGFPE (float inexact result)";
        case EXCEPTION_FLT_INVALID_OPERATION: return L"SIGFPE (float invalid operation)";
        case EXCEPTION_FLT_DENORMAL_OPERAND:  return L"SIGFPE (float denormal operand)";
        case 0xC0000409: /* fail fast */      return L"SIGABRT (fail fast / abort)";
        case EXCEPTION_BREAKPOINT:            return L"SIGTRAP (breakpoint)";
        case EXCEPTION_SINGLE_STEP:           return L"SIGTRAP (single step)";
        case 0x40010005: /* DBG_CONTROL_C */  return L"SIGINT (Ctrl+C)";
        case 0xE06D7363: /* MS C++ exc */     return L"unhandled C++ exception";
        case 0xE0434352: /* CLR exc */        return L"unhandled .NET exception";
        default:                              return L"unknown exception";
        }
    }

    static std::wstring Hex(ULONGLONG v, int width)
    {
        std::wostringstream oss;
        oss << std::hex << std::uppercase << std::setfill(L'0') << std::setw(width) << v;
        return oss.str();
    }

    static std::wstring ToWide(const char* s)
    {
        if (!s || !*s) return L"";
        int len = MultiByteToWideChar(CP_ACP, 0, s, -1, nullptr, 0);
        if (len <= 1) return L"";
        std::wstring ws(len - 1, L'\0');
        MultiByteToWideChar(CP_ACP, 0, s, -1, &ws[0], len);
        return ws;
    }

    // 解 GCC/Itanium ABI 修饰名, 如 _Z9FaultHerev / Z9FaultHerev → FaultHere()
    // 非 GCC 编译或非修饰名返回空字符串
    static std::string Demangle(const char* name)
    {
#if __has_include(<cxxabi.h>)
        if (!name || !*name) return {};
        // Itanium ABI: _Z<len><name>...  Windows 导出表可能省掉前导下划线
        std::string mangled;
        if (name[0] == '_' && name[1] == 'Z')
            mangled = name;
        else if (name[0] == 'Z' && name[1] >= '0' && name[1] <= '9')
            mangled = std::string("_") + name;
        else
            return {};
        int status = 0;
        char* demangled = abi::__cxa_demangle(mangled.c_str(), nullptr, nullptr, &status);
        if (status != 0 || !demangled)
            return {};
        std::string result(demangled);
        std::free(demangled);
        return result;
#else
        (void)name;
        return {};
#endif
    }

private:
    DWORD              m_pid;
    HANDLE             m_hProcess    = nullptr;
    HANDLE             m_attachEvent = nullptr;
    std::thread        m_thread;
    std::atomic<bool>  m_running{false};

    std::atomic<bool>  m_attached{false};
    std::atomic<DWORD> m_attachError{0};

    // minidump
    bool         m_dumpEnabled = false;
    bool         m_dumpWritten = false;
    std::wstring m_dumpPath;

    // 以下仅调试线程写, Stop() join 后读
    bool     m_symInit       = false;
    bool     m_initialBpSeen = false;
    bool     m_crashed       = false;
    bool     m_exited        = false;
    DWORD    m_exitCode      = 0;
    DWORD    m_exceptionCode = 0;
    DWORD64  m_exceptionAddr = 0;
    bool     m_avIsWrite     = false;
    DWORD64  m_avAddr        = 0;
    std::vector<Frame> m_frames;
};
