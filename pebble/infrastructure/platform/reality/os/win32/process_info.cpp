// win32/process_info.cpp —— Windows 进程元信息后端.
//
// 实现要点:
//   * 查询: OpenProcess + GetExitCodeProcess(存活) + QueryFullProcessImageNameW
//     (名称/路径) + GetProcessTimes(启动时间) + GetPriorityClass(优先级);
//     ppid/线程数/子进程数经 Toolhelp32 快照扫描; 命令行经
//     NtQueryInformationProcess 读目标 PEB(x64 布局), 失败静默留空;
//   * 枚举: Toolhelp32 快照;
//   * 存活探测: OpenProcess(SYNCHRONIZE) + WaitForSingleObject(0).
//   * 契约: 进程不存在时 queryProcessInfo 返回 IsRunning=false 的快照.

#include <infrastructure/platform/reality/process/native.hpp>

#include <string>

#include <foundation/containers/dynamic_array.hpp>
#include <foundation/type.hpp>
#include <infrastructure/platform/reality/os/win32/win32_support.hpp>

#include <psapi.h>
#include <tlhelp32.h>
#include <winternl.h>

#pragma comment(lib, "psapi.lib")

namespace pebble::infra::platform::impl {

namespace {

/**
 * @brief 读目标进程 PEB 中的命令行(x64 布局), 失败留空.
 */
void resolveCommandLine(HANDLE ProcessHandle, std::string& OutCommandLine) {
#if defined(_WIN64)
    using NtQueryInformationProcessFn = LONG(NTAPI*)(HANDLE, ULONG, PVOID,
                                                     ULONG, PULONG);
    auto const NtQueryInformationProcess = reinterpret_cast<NtQueryInformationProcessFn>(
        ::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
    if (NtQueryInformationProcess == nullptr) {
        return;
    }

    struct process_basic_information {
        PVOID Reserved1;
        PVOID PebBaseAddress;
        PVOID Reserved2[2];
        ULONG_PTR UniqueProcessId;
        PVOID Reserved3;
    };
    process_basic_information Basic{};
    ULONG Returned = 0;
    // 0 = ProcessBasicInformation
    if (NtQueryInformationProcess(ProcessHandle, 0, &Basic, sizeof(Basic),
                                  &Returned) != 0 || Basic.PebBaseAddress == nullptr) {
        return;
    }

    // x64: PEB + 0x20 → ProcessParameters
    ULONG_PTR ProcessParameters = 0;
    SIZE_T Read = 0;
    if (!::ReadProcessMemory(
            ProcessHandle,
            reinterpret_cast<BYTE const*>(Basic.PebBaseAddress) + 0x20,
            &ProcessParameters, sizeof(ProcessParameters), &Read)) {
        return;
    }

    // x64: RTL_USER_PROCESS_PARAMETERS + 0x70 → CommandLine UNICODE_STRING
    UNICODE_STRING CommandLine{};
    if (!::ReadProcessMemory(
            ProcessHandle,
            reinterpret_cast<BYTE const*>(ProcessParameters) + 0x70,
            &CommandLine, sizeof(CommandLine), &Read)) {
        return;
    }
    if (CommandLine.Buffer == nullptr || CommandLine.Length == 0) {
        return;
    }
    std::wstring Buffer(CommandLine.Length / sizeof(wchar_t), L'\0');
    if (!::ReadProcessMemory(ProcessHandle, CommandLine.Buffer, Buffer.data(),
                             CommandLine.Length, &Read)) {
        return;
    }
    OutCommandLine = impl::toUtf8(Buffer);
#endif
}

/**
 * @brief 优先级类 → 基础优先级(nice 语义的 Windows 镜像, 仅同平台比较).
 */
i32 basePriorityFromClass(DWORD PriorityClass) noexcept {
    switch (PriorityClass) {
        case IDLE_PRIORITY_CLASS:         return 4;
        case BELOW_NORMAL_PRIORITY_CLASS: return 6;
        case NORMAL_PRIORITY_CLASS:       return 8;
        case ABOVE_NORMAL_PRIORITY_CLASS: return 10;
        case HIGH_PRIORITY_CLASS:         return 13;
        case REALTIME_PRIORITY_CLASS:     return 24;
        default:                          return 0;
    }
}

} // namespace

std::expected<process_info, platform_error> queryNativeProcessInfo(process_id Pid) {
    process_info Info;
    Info.Pid = Pid;

    HANDLE const Handle = ::OpenProcess(
        PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE,
        static_cast<DWORD>(Pid));
    if (Handle == nullptr) {
        i32 const Code = static_cast<i32>(::GetLastError());
        if (Code == ERROR_INVALID_PARAMETER) {
            // 进程不存在: 按契约返回未运行快照
            return Info;
        }
        return std::unexpected(impl::makeWin32Error(Code, "打开进程失败"));
    }

    DWORD ExitCode = 0;
    Info.IsRunning = ::GetExitCodeProcess(Handle, &ExitCode)
                  && ExitCode == STILL_ACTIVE;

    wchar_t PathBuffer[MAX_PATH]{};
    DWORD PathSize = MAX_PATH;
    if (::QueryFullProcessImageNameW(Handle, 0, PathBuffer, &PathSize)) {
        Info.ImagePath = impl::toUtf8(PathBuffer);
        size_t const Separator = Info.ImagePath.find_last_of("\\/");
        Info.Name = Separator == std::string::npos
            ? Info.ImagePath : Info.ImagePath.substr(Separator + 1);
    }

    FILETIME Creation{};
    FILETIME Exit{};
    FILETIME Kernel{};
    FILETIME User{};
    if (::GetProcessTimes(Handle, &Creation, &Exit, &Kernel, &User)) {
        Info.StartTime = impl::fileTimeToU64(Creation);
    }
    Info.Priority = basePriorityFromClass(::GetPriorityClass(Handle));

    // ppid / 线程数 / 子进程数经一次快照扫描
    {
        HANDLE const Snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (Snapshot != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W Entry{};
            Entry.dwSize = sizeof(Entry);
            if (::Process32FirstW(Snapshot, &Entry)) {
                do {
                    if (Entry.th32ProcessID == static_cast<DWORD>(Pid)) {
                        Info.ParentPid = Entry.th32ParentProcessID;
                        Info.ThreadCount = Entry.cntThreads;
                    }
                    if (Entry.th32ParentProcessID == static_cast<DWORD>(Pid)) {
                        ++Info.ChildCount;
                    }
                } while (::Process32NextW(Snapshot, &Entry));
            }
            ::CloseHandle(Snapshot);
        }
    }

    resolveCommandLine(Handle, Info.CommandLine); // 失败静默留空
    ::CloseHandle(Handle);
    return Info;
}

std::expected<foundation::dynamic_array<process_info>, platform_error>
enumerateNativeProcesses() {
    foundation::dynamic_array<process_info> Result;
    HANDLE const Snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (Snapshot == INVALID_HANDLE_VALUE) {
        return std::unexpected(impl::makeWin32Error(
            static_cast<i32>(::GetLastError()), "进程快照失败"));
    }
    PROCESSENTRY32W Entry{};
    Entry.dwSize = sizeof(Entry);
    if (::Process32FirstW(Snapshot, &Entry)) {
        do {
            process_info Info;
            Info.Pid = Entry.th32ProcessID;
            Info.ParentPid = Entry.th32ParentProcessID;
            Info.Name = impl::toUtf8(Entry.szExeFile);
            Info.ThreadCount = Entry.cntThreads;
            Info.IsRunning = true;
            Result.append(std::move(Info));
        } while (::Process32NextW(Snapshot, &Entry));
    }
    ::CloseHandle(Snapshot);
    return Result;
}

bool isNativeProcessRunning(process_id Pid) noexcept {
    if (Pid == InvalidProcessId) {
        return false;
    }
    HANDLE const Handle = ::OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(Pid));
    if (Handle == nullptr) {
        return false;
    }
    bool const Running = ::WaitForSingleObject(Handle, 0) == WAIT_TIMEOUT;
    ::CloseHandle(Handle);
    return Running;
}

} // namespace pebble::infra::platform::impl
