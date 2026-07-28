#pragma once

#include <vector>
#include <string>
#include <sstream>
#include <map>
#include <algorithm>
#include <cstdint>
#include <windows.h>
#include <winioctl.h>
#include <iphlpapi.h>
#include <ws2tcpip.h>

#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "ws2_32.lib")

// ============================================================================
// 连接类型
// ============================================================================
enum class LinkType { TCP, UDP, SERIAL };

// ============================================================================
// TCP ESTATS 结构 (用于获取每连接 IO)
// ============================================================================
typedef enum _TCP_ESTATS_TYPE {
    TcpConnectionEstatsData    = 0,
    TcpConnectionEstatsSndCong = 1,
    TcpConnectionEstatsPath    = 2
} TCP_ESTATS_TYPE;

typedef struct _TCP_ESTATS_DATA_RW_v0 {
    BOOLEAN EnableCollection;
} TCP_ESTATS_DATA_RW_v0;

typedef struct _TCP_ESTATS_PATH_RW_v0 {
    BOOLEAN EnableCollection;
} TCP_ESTATS_PATH_RW_v0;

// TCP_ESTATS_PATH_ROD_v0 头部字段 (完整定义见 SDK tcpestats.h, MinGW 未提供)
// 缓冲区长于本结构, 只读取前面需要的字段
typedef struct _TCP_ESTATS_PATH_ROD_v0_PREFIX {
    ULONG FastRetran;
    ULONG Timeouts;
    ULONG SubsequentTimeouts;
    ULONG CurTimeoutCount;
    ULONG AbruptTimeouts;
    ULONG PktsRetrans;      // 含重传数据的报文数
    ULONG BytesRetrans;     // 重传字节数
} TCP_ESTATS_PATH_ROD_v0_PREFIX;

// ============================================================================
// 连接信息
// ============================================================================
struct LinkInfo
{
    LinkType    type;
    std::wstring localAddr;      // 本地 IP
    uint16_t    localPort = 0;   // 本地端口
    std::wstring remoteAddr;     // 远端 IP
    uint16_t    remotePort = 0;  // 远端端口
    std::wstring tcpState;       // TCP 状态 (仅 TCP 有效)
    std::wstring serialPort;     // 串口号   (仅 SERIAL 有效)
    ULONG64     ioSent    = 0;   // TCP 已发送字节 / SERIAL 累计发送字节
    ULONG64     ioRecv    = 0;   // TCP 已接收字节 / SERIAL 累计接收字节
    ULONG       retransPkts  = 0;    // TCP 重传报文数
    ULONG       retransBytes = 0;    // TCP 重传字节数
    bool        hasSerialIo  = false; // SERIAL: ioSent/ioRecv 是否有效
};

// ============================================================================
// NT 内部结构 (用于串口句柄枚举)
// ============================================================================
typedef LONG NTSTATUS;

typedef struct _SYSTEM_HANDLE_TABLE_ENTRY_INFO
{
    USHORT UniqueProcessId;
    USHORT CreatorBackTraceIndex;
    UCHAR  ObjectTypeIndex;
    UCHAR  HandleAttributes;
    USHORT HandleValue;
    PVOID  Object;
    ULONG  GrantedAccess;
} SYSTEM_HANDLE_TABLE_ENTRY_INFO;

typedef struct _SYSTEM_HANDLE_INFORMATION
{
    ULONG                           NumberOfHandles;
    SYSTEM_HANDLE_TABLE_ENTRY_INFO  Handles[1];
} SYSTEM_HANDLE_INFORMATION;

typedef struct _UNICODE_STRING_NT
{
    USHORT Length;
    USHORT MaximumLength;
    PWSTR  Buffer;
} UNICODE_STRING_NT;

typedef struct _OBJECT_NAME_INFORMATION
{
    UNICODE_STRING_NT Name;
} OBJECT_NAME_INFORMATION;

// ============================================================================
// 串口驱动累计统计 (ntddser.h, MinGW 未提供)
// ============================================================================
#ifndef FILE_DEVICE_SERIAL_PORT
#define FILE_DEVICE_SERIAL_PORT 1
#endif
#ifndef IOCTL_SERIAL_GET_STATS
#define IOCTL_SERIAL_GET_STATS \
    CTL_CODE(FILE_DEVICE_SERIAL_PORT, 36, METHOD_BUFFERED, FILE_ANY_ACCESS)
#endif

typedef struct _SERIALPERF_STATS
{
    ULONG ReceivedCount;            // 累计接收字节
    ULONG TransmittedCount;         // 累计发送字节
    ULONG FrameErrorCount;
    ULONG SerialOverrunErrorCount;
    ULONG BufferOverrunErrorCount;
    ULONG ParityErrorCount;
} SERIALPERF_STATS;

// ============================================================================
// LinkWatcher
// ============================================================================
class LinkWatcher
{
public:
    explicit LinkWatcher(DWORD pid) : m_pid(pid) {}

    // 获取该进程所有连接 (TCP + UDP + 串口)
    std::vector<LinkInfo> GetConnections() const
    {
        std::vector<LinkInfo> result;
        GetTcpConnections(result);
        GetUdpConnections(result);
        GetSerialConnections(result);
        return result;
    }

    // // 获取该进程打开的文件列表
    // std::vector<std::wstring> GetOpenFiles() const
    // {
    //     return EnumerateFiles();
    // }

private:
    // ------------------------------------------------------------------------
    // TCP 连接枚举
    // ------------------------------------------------------------------------
    void GetTcpConnections(std::vector<LinkInfo>& out) const
    {
        ULONG bufSize = 0;
        GetExtendedTcpTable(nullptr, &bufSize, FALSE, AF_INET,
                            TCP_TABLE_OWNER_PID_ALL, 0);
        if (bufSize == 0) return;

        std::vector<BYTE> buffer(bufSize);
        auto* table = reinterpret_cast<MIB_TCPTABLE_OWNER_PID*>(buffer.data());

        if (GetExtendedTcpTable(table, &bufSize, FALSE, AF_INET,
                                TCP_TABLE_OWNER_PID_ALL, 0) != NO_ERROR)
            return;

        // 动态加载 GetPerTcpConnectionEStats (Vista+)
        static auto pGetPerTcpEStats =
            (ULONG (WINAPI*)(PMIB_TCPROW, TCP_ESTATS_TYPE,
                             PUCHAR, ULONG, ULONG,
                             PUCHAR, ULONG, ULONG, PULONG))
            GetProcAddress(GetModuleHandleW(L"iphlpapi.dll"),
                           "GetPerTcpConnectionEStats");

        for (DWORD i = 0; i < table->dwNumEntries; ++i)
        {
            const auto& row = table->table[i];
            if (row.dwOwningPid != m_pid) continue;

            LinkInfo info;
            info.type       = LinkType::TCP;
            info.localAddr  = AddrToWide(row.dwLocalAddr);
            info.localPort  = NtohsPort(row.dwLocalPort);
            info.remoteAddr = AddrToWide(row.dwRemoteAddr);
            info.remotePort = NtohsPort(row.dwRemotePort);
            info.tcpState   = TcpStateToString(row.dwState);

            // --- 查询该 TCP 连接的 IO 字节数 ---
            if (pGetPerTcpEStats)
            {
                MIB_TCPROW connId;
                connId.dwLocalAddr  = row.dwLocalAddr;
                connId.dwLocalPort  = row.dwLocalPort;
                connId.dwRemoteAddr = row.dwRemoteAddr;
                connId.dwRemotePort = row.dwRemotePort;
                connId.dwState      = row.dwState;

                // 启用统计采集
                TCP_ESTATS_DATA_RW_v0 rw;
                rw.EnableCollection = TRUE;
                pGetPerTcpEStats(&connId, TcpConnectionEstatsData,
                                 (PUCHAR)&rw, 0, sizeof(rw),
                                 nullptr, 0, 0, nullptr);

                // 获取只读统计数据 (动态获取所需缓冲区大小)
                ULONG rosSize = 0;
                pGetPerTcpEStats(&connId, TcpConnectionEstatsData,
                                 nullptr, 0, 0,
                                 nullptr, 0, 0, &rosSize);
                if (rosSize > 0)
                {
                    std::vector<BYTE> rosBuf(rosSize);
                    if (pGetPerTcpEStats(&connId, TcpConnectionEstatsData,
                                         nullptr, 0, 0,
                                         rosBuf.data(), 0, rosSize, nullptr) == NO_ERROR)
                    {
                        // DataBytesOut 和 DataBytesIn 是前两个 ULONG64 字段
                        info.ioSent = *reinterpret_cast<ULONG64*>(rosBuf.data());
                        info.ioRecv = *reinterpret_cast<ULONG64*>(rosBuf.data() + 8);
                    }
                }

                // --- 查询该 TCP 连接的重传统计 (Path estats) ---
                TCP_ESTATS_PATH_RW_v0 pathRw;
                pathRw.EnableCollection = TRUE;
                pGetPerTcpEStats(&connId, TcpConnectionEstatsPath,
                                 (PUCHAR)&pathRw, 0, sizeof(pathRw),
                                 nullptr, 0, 0, nullptr);

                ULONG pathSize = 0;
                pGetPerTcpEStats(&connId, TcpConnectionEstatsPath,
                                 nullptr, 0, 0,
                                 nullptr, 0, 0, &pathSize);
                if (pathSize >= sizeof(TCP_ESTATS_PATH_ROD_v0_PREFIX))
                {
                    std::vector<BYTE> pathBuf(pathSize);
                    if (pGetPerTcpEStats(&connId, TcpConnectionEstatsPath,
                                         nullptr, 0, 0,
                                         pathBuf.data(), 0, pathSize, nullptr) == NO_ERROR)
                    {
                        auto* rod = reinterpret_cast<TCP_ESTATS_PATH_ROD_v0_PREFIX*>(pathBuf.data());
                        info.retransPkts  = rod->PktsRetrans;
                        info.retransBytes = rod->BytesRetrans;
                    }
                }
            }

            out.push_back(info);
        }
    }

    // ------------------------------------------------------------------------
    // UDP 端点枚举
    // ------------------------------------------------------------------------
    void GetUdpConnections(std::vector<LinkInfo>& out) const
    {
        ULONG bufSize = 0;
        GetExtendedUdpTable(nullptr, &bufSize, FALSE, AF_INET,
                            UDP_TABLE_OWNER_PID, 0);
        if (bufSize == 0) return;

        std::vector<BYTE> buffer(bufSize);
        auto* table = reinterpret_cast<MIB_UDPTABLE_OWNER_PID*>(buffer.data());

        if (GetExtendedUdpTable(table, &bufSize, FALSE, AF_INET,
                                UDP_TABLE_OWNER_PID, 0) != NO_ERROR)
            return;

        for (DWORD i = 0; i < table->dwNumEntries; ++i)
        {
            const auto& row = table->table[i];
            if (row.dwOwningPid != m_pid) continue;

            LinkInfo info;
            info.type       = LinkType::UDP;
            info.localAddr  = AddrToWide(row.dwLocalAddr);
            info.localPort  = NtohsPort(row.dwLocalPort);
            info.remoteAddr = L"*";
            info.remotePort = 0;
            out.push_back(info);
        }
    }

    // ------------------------------------------------------------------------
    // 串口枚举 (通过 NT 句柄表)
    // ------------------------------------------------------------------------
    void GetSerialConnections(std::vector<LinkInfo>& out) const
    {
        // 动态加载 ntdll 函数
        static auto pNtQuerySystemInformation =
            (NTSTATUS (NTAPI*)(ULONG, PVOID, ULONG, PULONG))
            GetProcAddress(GetModuleHandleW(L"ntdll.dll"),
                           "NtQuerySystemInformation");
        static auto pNtQueryObject =
            (NTSTATUS (NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG))
            GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryObject");

        if (!pNtQuerySystemInformation || !pNtQueryObject)
            return;

        //  --- 获取序列号映射: \Device\Serial0 -> COM1 ---
        auto serialMap = BuildSerialMap();

        //  --- 枚举系统所有句柄 ---
        ULONG bufSize = 0x200000;  // 2MB 初始值, 一般够用
        std::vector<BYTE> buffer;
        NTSTATUS status;
        ULONG retLen = 0;

        while (true)
        {
            buffer.resize(bufSize);
            status = pNtQuerySystemInformation(0x10 /*SystemHandleInformation*/,
                                               buffer.data(), bufSize, &retLen);
            if (status == 0) break;                          // 成功
            if (status == 0xC0000004 /*STATUS_INFO_LENGTH_MISMATCH*/)
            {
                bufSize = retLen + (retLen >> 2);            // 加大缓冲区
                if (bufSize > 64 * 1024 * 1024) return;      // 保护上限
                continue;
            }
            return;  // 其他错误
        }

        auto* handleInfo = reinterpret_cast<SYSTEM_HANDLE_INFORMATION*>(buffer.data());

        for (ULONG i = 0; i < handleInfo->NumberOfHandles; ++i)
        {
            const auto& entry = handleInfo->Handles[i];
            if (entry.UniqueProcessId != m_pid) continue;

            HANDLE hDup = nullptr;
            HANDLE hProc = OpenProcess(PROCESS_DUP_HANDLE, FALSE, m_pid);
            if (!hProc) continue;

            BOOL ok = DuplicateHandle(hProc, (HANDLE)(ULONG_PTR)entry.HandleValue,
                                      GetCurrentProcess(), &hDup,
                                      0, FALSE, DUPLICATE_SAME_ACCESS);
            CloseHandle(hProc);
            if (!ok || !hDup) continue;

            std::wstring objName = QueryObjectName(pNtQueryObject, hDup);
            if (objName.empty())
            {
                CloseHandle(hDup);
                continue;
            }

            // 检查是否为串口设备
            for (const auto& [devName, comName] : serialMap)
            {
                if (objName.find(devName) != std::wstring::npos)
                {
                    LinkInfo info;
                    info.type       = LinkType::SERIAL;
                    info.serialPort = comName;

                    // 查询串口驱动的累计收发字节 (部分 USB 转串口驱动不支持, 失败则保持无效)
                    SERIALPERF_STATS stats{};
                    DWORD returned = 0;
                    if (DeviceIoControl(hDup, IOCTL_SERIAL_GET_STATS,
                                        nullptr, 0, &stats, sizeof(stats),
                                        &returned, nullptr)
                        && returned >= sizeof(stats))
                    {
                        info.ioRecv      = stats.ReceivedCount;
                        info.ioSent      = stats.TransmittedCount;
                        info.hasSerialIo = true;
                    }

                    out.push_back(info);
                    break;
                }
            }

            CloseHandle(hDup);
        }
    }

    // --- 构建 \Device\Serial0 <-> COM1 映射 ---
    static std::vector<std::pair<std::wstring, std::wstring>> BuildSerialMap()
    {
        std::vector<std::pair<std::wstring, std::wstring>> mapping;
        // 通过 QueryDosDevice 遍历可能的串口设备
        wchar_t target[512];
        for (int i = 1; i <= 256; ++i)
        {
            std::wstring dos = L"COM" + std::to_wstring(i);
            if (QueryDosDeviceW(dos.c_str(), target, 512))
                mapping.emplace_back(target, dos);  // target 是 \Device\Serial0 这样的 NT 路径
        }
        return mapping;
    }

    // --- 查询句柄对应的对象名 ---
    static std::wstring QueryObjectName(NTSTATUS (NTAPI* pNtQueryObject)(HANDLE, ULONG, PVOID, ULONG, PULONG),
                                        HANDLE h)
    {
        ULONG retLen = 0;
        NTSTATUS st = pNtQueryObject(h, 1 /*ObjectNameInformation*/, nullptr, 0, &retLen);
        if (st != 0xC0000023 /*STATUS_BUFFER_TOO_SMALL*/ && st != 0xC0000004 && st != 0)
            return {};

        std::vector<BYTE> buf(retLen + 256);
        st = pNtQueryObject(h, 1, buf.data(), (ULONG)buf.size(), &retLen);
        if (st != 0) return {};

        auto* nameInfo = reinterpret_cast<OBJECT_NAME_INFORMATION*>(buf.data());
        if (!nameInfo->Name.Buffer)
            return {};

        return std::wstring(nameInfo->Name.Buffer,
                            nameInfo->Name.Length / sizeof(wchar_t));
    }

    // // ------------------------------------------------------------------------
    // // 打开文件枚举 (复用句柄扫描逻辑)  -- TODO: 先注释, 后续启用
    // // ------------------------------------------------------------------------
    // std::vector<std::wstring> EnumerateFiles() const
    // {
    //     ... (见 git history)
    // }
    //
    // static std::map<std::wstring, std::wstring> BuildVolumeMap() { ... }
    // static std::wstring NtPathToDosPath(...) { ... }

    // ------------------------------------------------------------------------
    // 工具函数
    // ------------------------------------------------------------------------
    static std::wstring AddrToWide(DWORD addr)
    {
        DWORD a = ntohl(addr);  // 网络字节序 → 主机字节序
        std::wostringstream oss;
        oss << ((a >> 24) & 0xFF) << L'.'
            << ((a >> 16) & 0xFF) << L'.'
            << ((a >> 8)  & 0xFF) << L'.'
            << ( a        & 0xFF);
        return oss.str();
    }

    static uint16_t NtohsPort(DWORD port)
    {
        return ntohs((u_short)port);
    }

    static std::wstring TcpStateToString(DWORD state)
    {
        switch (state)
        {
        case MIB_TCP_STATE_CLOSED:     return L"CLOSED";
        case MIB_TCP_STATE_LISTEN:     return L"LISTEN";
        case MIB_TCP_STATE_SYN_SENT:   return L"SYN_SENT";
        case MIB_TCP_STATE_SYN_RCVD:   return L"SYN_RCVD";
        case MIB_TCP_STATE_ESTAB:      return L"ESTABLISHED";
        case MIB_TCP_STATE_FIN_WAIT1:  return L"FIN_WAIT1";
        case MIB_TCP_STATE_FIN_WAIT2:  return L"FIN_WAIT2";
        case MIB_TCP_STATE_CLOSE_WAIT: return L"CLOSE_WAIT";
        case MIB_TCP_STATE_CLOSING:    return L"CLOSING";
        case MIB_TCP_STATE_LAST_ACK:   return L"LAST_ACK";
        case MIB_TCP_STATE_TIME_WAIT:  return L"TIME_WAIT";
        case MIB_TCP_STATE_DELETE_TCB: return L"DELETE_TCB";
        default:                       return L"UNKNOWN";
        }
    }

private:
    DWORD m_pid;
};
