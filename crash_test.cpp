// 崩溃演示程序: 倒计时 3 秒后触发空指针写入 (SIGSEGV)
// 编译: g++ -O0 -Wl,--export-all-symbols crash_test.cpp -o bin/crash_test.exe
// (--export-all-symbols 让 dbghelp 能从导出表解析函数名)
#include <cstdio>
#include <windows.h>

__attribute__((noinline)) void FaultHere()
{
    *(volatile int*)nullptr = 42;   // SIGSEGV: write to address 0x0
}

__attribute__((noinline)) void DoWork()
{
    FaultHere();
}

int main()
{
    for (int i = 3; i > 0; --i)
    {
        printf("crash_test: crash in %d...\n", i);
        fflush(stdout);
        Sleep(1000);
    }
    DoWork();
    return 0;
}
