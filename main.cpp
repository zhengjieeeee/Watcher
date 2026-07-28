#include <iostream>
#include <string>
#include <conio.h>
#include <winsock2.h>
#include <windows.h>
#include <tlhelp32.h>
#include "printer.hpp"
#include "DebugWatcher.hpp"

DWORD GetProcessIdByName(const std::wstring& processName)
{
    DWORD pid = 0;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return 0;

    PROCESSENTRY32W pe32;
    pe32.dwSize = sizeof(pe32);

    if (Process32FirstW(snapshot, &pe32))
    {
        do
        {
            if (processName == pe32.szExeFile)
            {
                pid = pe32.th32ProcessID;
                break;
            }
        } while (Process32NextW(snapshot, &pe32));
    }

    CloseHandle(snapshot);
    return pid;
}

int main(int argc, char* argv[])
{
    if (argc < 2)
    {
        std::cerr << "[error]: " << argv[0] << " please input a running exe" << std::endl;
        return 1;
    }

    int len = MultiByteToWideChar(CP_ACP, 0, argv[1], -1, nullptr, 0);
    std::wstring processName(len, L'\0');
    MultiByteToWideChar(CP_ACP, 0, argv[1], -1, &processName[0], len);
    if (!processName.empty() && processName.back() == L'\0')
        processName.pop_back();

    // 没找到进程则等待其启动 (可按任意键取消)
    DWORD pid = GetProcessIdByName(processName);
    if (pid == 0)
    {
        std::wcout << L"[info]: waiting for process \"" << processName
                   << L"\" to start... (press any key to cancel)" << std::endl;

        while ((pid = GetProcessIdByName(processName)) == 0)
        {
            if (_kbhit())
            {
                _getch();       // 消费掉按键
                std::wcout << L"\n[info]: watcher stopped" << std::endl;
                return 0;
            }
            Sleep(500);
        }
    }
    // 等待提示会由 Printer::Start() 的一次性清屏顺带清除

    std::wcout << L"[info]: " << processName << L" -> PID: " << pid << std::endl;

    // 附加调试器监控崩溃 (先于 Printer 清屏, 失败时警告可见)
    DebugWatcher debugger(pid);
    debugger.SetDumpEnabled(true);   // 崩溃时在 exe 目录的 watcher\ 下生成 .dmp
    if (!debugger.Start())
        std::wcerr << L"[warn]: failed to attach debugger (error "
                   << debugger.AttachError()
                   << L"), crash monitoring disabled" << std::endl;

    // 启动监控打印
    Printer printer(pid, processName, 1000);
    printer.Start();

    // 同时监听: 目标进程退出 + 用户按键
    HANDLE hProcess = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (hProcess)
    {
        while (WaitForSingleObject(hProcess, 100) == WAIT_TIMEOUT)
        {
            if (_kbhit())       // 任意键按下 → 退出
            {
                _getch();       // 消费掉按键
                break;
            }
        }
        CloseHandle(hProcess);
    }
    else
    {
        _getch();               // 打不开进程则等按键退出
    }

    printer.Stop();  // 等待打印线程退出
    debugger.Stop(); // 结束调试线程 (目标还活着则分离)

    debugger.PrintReport();  // 崩溃报告 / 无异常结论

    std::wcout << L"\n[info]: watcher stopped" << std::endl;

    return 0;
}