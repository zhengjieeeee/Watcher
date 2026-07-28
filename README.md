# Watcher

一个 Windows 进程监控工具。附加到目标进程后同时做两件事：**实时资源仪表盘** + **崩溃自动捕获**。

```
watcher.exe <进程名>

# 例: 监控正在运行的 notepad.exe
watcher.exe notepad.exe
# 目标还没启动? 自动等待, 启动后立即附加
```

---

## 功能

### 实时资源仪表盘

以每秒 1 次的频率刷新，覆盖显示不滚屏：

![仪表盘截图](./img/1.png)

<!-- IMAGE: 仪表盘截图 — 显示一个正在运行进程的完整 TUI 画面, 含内存/CPU/线程/句柄/启动时间/运行时长/连接表 -->

- 内存占用 (WorkingSet)
- CPU 使用率（占全核百分比）
- 线程数、句柄数
- 进程启动时间、运行时长
- **TCP 连接列表** — 两端地址:端口、状态、已收发字节、重传报文数
- UDP 绑定端点
- 串口占用 — 端口号、累计收发字节

### 崩溃自动捕获

目标进程发生未处理异常时：

![崩溃报告截图](./img/2.png)

- 异常类型映射为类 Unix 信号名（SIGSEGV / SIGILL / SIGFPE / SIGABRT …）
- 访问违例：**读/写类型 + 故障地址**
- 崩溃线程**完整调用栈**，带符号名 + 指令偏移
- GCC 修饰名自动还原：`Z9FaultHerev` → `FaultHere()`
- 自动写出 **Minidump** (.dmp) 文件到 `<exe目录>/watcher/`
- 正常退出时报告退出码

<!-- IMAGE: 崩溃报告截图 — 显示完整的 [error] 输出块, 从上到下包含异常行、故障行、栈回溯帧、Minidump 路径 -->

### Minidump

崩溃时自动写出 `.dmp` 文件，用 Visual Studio 或 WinDbg 打开后可查看：

![WinDbg截图](./img/3.png)

- 精确到**行号**的崩溃位置
- 所有线程的调用栈和寄存器
- 堆内存、句柄表、已加载模块

<!-- IMAGE: Visual Studio 打开 .dmp 截图 — 崩溃行高亮 + 调用栈窗口 + 局部变量窗口（可选,如果方便的话） -->

---

## 使用

### 编译

```bash
mkdir build && cd build
cmake .. -G "MinGW Makefiles"
cmake --build .
```

产出 `bin/watcher.exe`，静态链接所有 MinGW 运行时，**3.4MB 单文件**，复制到任意 Windows Vista+ 电脑直接运行。

### 运行

```bash
# 监控已运行的进程
watcher.exe myapp.exe

# 进程还没启动? watcher 会循环等待, 启动后自动附加
# 按任意键退出监控
```

### 崩溃演示

```bash
# 终端1: 启动监控 (crash_test.exe 还没运行, watcher 进入等待)
.\bin\watcher.exe crash_test.exe

# 终端2: 启动崩溃程序 (3 秒倒计时后写空指针)
.\bin\crash_test.exe
```

---

## 崩溃报告示例

```
[error]: target process crashed!
  Exception: SIGSEGV (access violation) (code 0xC0000005) at 0x0000000000401555
  Fault:     write access to 0x0000000000000000
  Stack trace (most recent call first):
    #00 0x0000000000401555  FaultHere()+0x5
    #01 0x000000000040156A  DoWork()+0xD
    #02 0x00000000004015CB  main+0x5A
    #03 0x00000000004013C7  <unknown>
    #04 0x00000000004014FB  <unknown>
    #05 0x00007FF81CC7E957  BaseThreadInitThunk+0x17
    #06 0x00007FF81DA0AD6C  RtlUserThreadStart+0x2C

  Minidump:   D:\program\TYRS\other\Watcher\bin\watcher\crash_26172_20260728_093026.dmp

[info]: watcher stopped
```

调用链一目了然：`main` → `DoWork()` → `FaultHere()` → 写地址 0x0 崩溃。

---

## 项目结构

```
Watcher/
├── main.cpp             # 入口: 进程名→PID, 等待目标启动, 协调各监视器
├── DebugWatcher.hpp     # 崩溃监控: 调试器附加, 异常捕获, 栈回溯, Minidump
├── MemoryWatcher.hpp    # 资源采集: 内存, CPU, 线程数, 句柄数
├── LinkWatcher.hpp      # 连接采集: TCP/UDP/串口连接及 IO 统计
├── printer.hpp          # TUI 仪表盘: 实时覆盖刷新显示
├── crash_test.cpp       # 崩溃演示程序 (空指针写入)
├── CMakeLists.txt
└── README.md
```

---

## 技术细节

### 崩溃监控 (`DebugWatcher.hpp`)

| 机制       | 实现                                                                       |
| -------- | ------------------------------------------------------------------------ |
| 附加方式     | `DebugActiveProcess` 以调试器身份绑定目标                                          |
| 异常判定     | 首次机会交给程序自身处理，二次机会 = 崩溃                                                   |
| 栈回溯      | `StackWalk64` (x64)，从崩溃线程 RIP/RSP/RBP 遍历，最多 32 帧                         |
| 符号解析     | `SymFromAddr` → PDB > 导出表；`SYMOPT_UNDNAME` + `__cxa_demangle` 还原 GCC 修饰名 |
| 源文件行号    | `SymGetLineFromAddr64`（需 `-g` 编译）                                        |
| Minidump | `MiniDumpWriteDump` + `MiniDumpNormal`，含系统信息、模块、线程上下文、栈内存                |

### 连接监控 (`LinkWatcher.hpp`)

| 连接类型 | 所用 API                                                                            |
| ---- | --------------------------------------------------------------------------------- |
| TCP  | `GetExtendedTcpTable` + `GetPerTcpConnectionEStats` (IO 统计 + 重传)                  |
| UDP  | `GetExtendedUdpTable`                                                             |
| 串口   | `NtQuerySystemInformation` 句柄表扫描 + `QueryDosDevice` 映射 + `IOCTL_SERIAL_GET_STATS` |

### 可移植性

- 静态链接所有 MinGW 运行时 (`libgcc`, `libstdc++`, `libwinpthread`)
- 仅依赖 6 个 Windows 系统 DLL，Vista+ 全部自带
- 单文件部署，无需安装

### 限制

- 仅支持 **64 位**目标进程
- 仅支持 Windows Vista 及以上
- 以调试器附加后若 watcher 被强杀，目标进程也会被系统终止

## License

MIT
