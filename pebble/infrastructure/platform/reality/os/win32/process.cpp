// process_win32.cpp —— Windows 进程后端.
//
// 实现要点:
//   * spawn 经 STARTUPINFOEXW + PROC_THREAD_ATTRIBUTE_HANDLE_LIST 精确传递
//     子进程端管道句柄(替代 bInheritHandles 全量继承);
//   * 优雅终止: NewProcessGroup 控制台子进程先广播 CTRL_BREAK 给 3 秒清理
//     窗口, 超时/失败降级 TerminateProcess;
//   * killTree 经 Toolhelp32 快照建父子表, 按深度从深到浅终止;
//   * 元信息保存在进程对象自身(基类进程树节点), spawn 时定格出生快照
//     并挂入进程树(impl::adoptChild); PEB 命令行解析在同目录
//     process_info.cpp(原生查询桥).

#include <infrastructure/platform/reality/process/process.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>
#include <utility>

#include <foundation/common.hpp>
#include <infrastructure/platform/reality/os/win32/win32_support.hpp>

#include <tlhelp32.h>

namespace pebble::infra::platform {

class process::platform_related_process : public impl::process_tree_node {
public:
    HANDLE ProcessHandle{nullptr};
    bool Detached{false};
    bool NewProcessGroup{false};
    std::optional<exit_status> LastExit;

    ~platform_related_process() {
        if (ProcessHandle != nullptr) {
            ::CloseHandle(ProcessHandle);
            ProcessHandle = nullptr;
        }
    }
};

#include <infrastructure/platform/reality/process/process_access.hpp>

process::process() noexcept = default;
process::process(process&& Other) noexcept = default;
process& process::operator=(process&& Other) noexcept = default;

std::expected<process, platform_error> process::spawn(spawn_spec const& Spec) {
    if (Spec.Executable.empty()) {
        return std::unexpected(
            platform_error{ERROR_INVALID_PARAMETER, "可执行文件路径为空"});
    }

    std::wstring const Executable = impl::toWide(Spec.Executable);
    if (Executable.empty()) {
        return std::unexpected(
            platform_error{ERROR_INVALID_PARAMETER, "可执行文件路径 UTF-8 转换失败"});
    }

    // 子进程端句柄白名单(仅列出的句柄会被继承)
    std::array<HANDLE, 3> InheritList{};
    u32 InheritCount = 0;

    STARTUPINFOEXW Startup{};
    Startup.StartupInfo.cb = sizeof(STARTUPINFOEXW);
    Startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    Startup.StartupInfo.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);
    Startup.StartupInfo.hStdOutput = ::GetStdHandle(STD_OUTPUT_HANDLE);
    Startup.StartupInfo.hStdError = ::GetStdHandle(STD_ERROR_HANDLE);

    if (Spec.StandardInput != nullptr) {
        Startup.StartupInfo.hStdInput = reinterpret_cast<HANDLE>(
            Spec.StandardInput->obtainNativeReadHandle());
        InheritList[InheritCount++] = Startup.StartupInfo.hStdInput;
    }
    if (Spec.StandardOutput != nullptr) {
        Startup.StartupInfo.hStdOutput = reinterpret_cast<HANDLE>(
            Spec.StandardOutput->obtainNativeWriteHandle());
        InheritList[InheritCount++] = Startup.StartupInfo.hStdOutput;
    }
    if (Spec.StandardError != nullptr) {
        Startup.StartupInfo.hStdError = reinterpret_cast<HANDLE>(
            Spec.StandardError->obtainNativeWriteHandle());
        InheritList[InheritCount++] = Startup.StartupInfo.hStdError;
    }

    // 属性列表: 句柄继承白名单
    SIZE_T AttributeSize = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &AttributeSize);
    auto* AttributeList = static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(
        ::malloc(AttributeSize));
    if (AttributeList == nullptr) {
        return std::unexpected(
            platform_error{ERROR_NOT_ENOUGH_MEMORY, "进程属性列表分配失败"});
    }
    if (!::InitializeProcThreadAttributeList(AttributeList, 1, 0, &AttributeSize)) {
        i32 const Code = static_cast<i32>(::GetLastError());
        ::free(AttributeList);
        return std::unexpected(impl::makeWin32Error(Code, "进程属性列表初始化失败"));
    }
    // 关键: 属性列表必须挂到 STARTUPINFOEXW 上, 否则句柄白名单整体失效
    Startup.lpAttributeList = AttributeList;
    if (InheritCount > 0
        && !::UpdateProcThreadAttribute(
            AttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            InheritList.data(), InheritCount * sizeof(HANDLE), nullptr, nullptr)) {
        i32 const Code = static_cast<i32>(::GetLastError());
        ::DeleteProcThreadAttributeList(AttributeList);
        ::free(AttributeList);
        return std::unexpected(impl::makeWin32Error(Code, "句柄继承列表设置失败"));
    }

    DWORD Flags = CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT;
    if (Spec.NewProcessGroup) {
        Flags |= CREATE_NEW_PROCESS_GROUP;
    }
    if (Spec.Detached) {
        Flags |= DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP;
    }
    if (Spec.HideConsole) {
        Flags |= CREATE_NO_WINDOW;
    }

    std::wstring const CommandLine = impl::buildCommandLine(Spec.Executable, Spec.Arguments);
    std::wstring EnvironmentBlock = Spec.Environment
        ? impl::buildEnvironmentBlock(*Spec.Environment) : std::wstring{};
    std::wstring const WorkingDirectory = Spec.WorkingDirectory
        ? impl::toWide(*Spec.WorkingDirectory) : std::wstring{};
    // CreateProcessW 要求可变命令行缓冲(可能会就地修改)
    std::wstring MutableCommandLine = CommandLine;

    PROCESS_INFORMATION ProcInfo{};
    BOOL const Ok = ::CreateProcessW(
        Executable.c_str(), MutableCommandLine.data(), nullptr, nullptr,
        InheritCount > 0 ? TRUE : FALSE, Flags,
        Spec.Environment ? EnvironmentBlock.data() : nullptr,
        Spec.WorkingDirectory ? WorkingDirectory.c_str() : nullptr,
        &Startup.StartupInfo, &ProcInfo);
    i32 const CreateError = static_cast<i32>(::GetLastError());
    ::DeleteProcThreadAttributeList(AttributeList);
    ::free(AttributeList);

    if (!Ok) {
        return std::unexpected(impl::makeWin32Error(CreateError, "进程创建失败"));
    }
    ::CloseHandle(ProcInfo.hThread);

    process Result;
    Result.ProcessState = std::make_unique<platform_related_process>();
    Result.ProcessState->ProcessHandle = ProcInfo.hProcess;
    Result.ProcessState->Pid = static_cast<process_id>(ProcInfo.dwProcessId);
    Result.ProcessState->Detached = Spec.Detached;
    Result.ProcessState->NewProcessGroup = Spec.NewProcessGroup;
    impl::adoptChild(*Result.ProcessState, Spec); // 定格出生快照 + 挂进程树(含启动时间)

    // 子进程端句柄由 spawn 负责在父进程侧关闭, 否则对端读不到 EOF
    if (Spec.StandardInput != nullptr) {
        Spec.StandardInput->closeReadEnd();
    }
    if (Spec.StandardOutput != nullptr) {
        Spec.StandardOutput->closeWriteEnd();
    }
    if (Spec.StandardError != nullptr) {
        Spec.StandardError->closeWriteEnd();
    }
    return Result;
}

std::expected<std::optional<exit_status>, platform_error> process::tryWait() {
    if (!ProcessState || ProcessState->ProcessHandle == nullptr) {
        return std::unexpected(platform_error{ERROR_INVALID_HANDLE, "进程对象未持有有效进程"});
    }
    DWORD Code = 0;
    if (!::GetExitCodeProcess(ProcessState->ProcessHandle, &Code)) {
        return std::unexpected(impl::makeWin32Error(
            static_cast<i32>(::GetLastError()), "查询进程退出码失败"));
    }
    if (Code == STILL_ACTIVE) {
        return std::nullopt;
    }
    exit_status const Status{EProcessState::Exited, static_cast<i32>(Code)};
    ProcessState->LastExit = Status;
    ProcessState->IsRunning = false; // 树内缓存状态同步
    return Status;
}

std::expected<exit_status, platform_error> process::wait(u64 TimeoutMilliseconds) {
    if (!ProcessState || ProcessState->ProcessHandle == nullptr) {
        return std::unexpected(platform_error{ERROR_INVALID_HANDLE, "进程对象未持有有效进程"});
    }
    DWORD const Timeout = TimeoutMilliseconds == InfiniteTimeoutMilliseconds
        ? INFINITE
        : static_cast<DWORD>(std::min<u64>(
            TimeoutMilliseconds, std::numeric_limits<DWORD>::max()));
    DWORD const WaitResult = ::WaitForSingleObject(ProcessState->ProcessHandle, Timeout);
    if (WaitResult == WAIT_TIMEOUT) {
        return std::unexpected(platform_error{WAIT_TIMEOUT, "等待进程退出超时"});
    }
    if (WaitResult != WAIT_OBJECT_0) {
        return std::unexpected(impl::makeWin32Error(
            static_cast<i32>(::GetLastError()), "等待进程失败"));
    }
    DWORD Code = 0;
    if (!::GetExitCodeProcess(ProcessState->ProcessHandle, &Code)) {
        return std::unexpected(impl::makeWin32Error(
            static_cast<i32>(::GetLastError()), "查询进程退出码失败"));
    }
    exit_status const Status{EProcessState::Exited, static_cast<i32>(Code)};
    ProcessState->LastExit = Status;
    ProcessState->IsRunning = false; // 树内缓存状态同步
    return Status;
}

bool process::terminate(bool IsForce) {
    if (!ProcessState || ProcessState->ProcessHandle == nullptr) {
        return false;
    }
    if (!IsForce && ProcessState->NewProcessGroup) {
        // 先礼后兵: 对子进程组广播 CTRL_BREAK, 给 3 秒清理窗口
        // (仅双方共享控制台时生效, 失败静默降级强杀)
        if (::GenerateConsoleCtrlEvent(
                CTRL_BREAK_EVENT, static_cast<DWORD>(pid()))) {
            auto Waited = wait(3000);
            if (Waited) {
                return true;
            }
        }
    }
    if (!::TerminateProcess(ProcessState->ProcessHandle, 1)) {
        return false;
    }
    return true;
}

bool process::kill() noexcept {
    return terminate(true);
}

bool process::killTree() {
    if (!ProcessState || ProcessState->ProcessHandle == nullptr) {
        return false;
    }

    // 快照建父子表, BFS 收集全部后代
    foundation::dynamic_array<u64> Descendants;
    {
        HANDLE const Snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (Snapshot == INVALID_HANDLE_VALUE) {
            return false;
        }
        struct entry {
            u64 Pid;
            u64 ParentPid;
        };
        foundation::dynamic_array<entry> Entries;
        PROCESSENTRY32W Entry{};
        Entry.dwSize = sizeof(Entry);
        if (::Process32FirstW(Snapshot, &Entry)) {
            do {
                Entries.append({Entry.th32ProcessID, Entry.th32ParentProcessID});
            } while (::Process32NextW(Snapshot, &Entry));
        }
        ::CloseHandle(Snapshot);

        foundation::dynamic_array<u64> Frontier{pid()};
        while (!Frontier.empty()) {
            foundation::dynamic_array<u64> Next;
            for (u64 const Parent : Frontier) {
                for (auto const& Item : Entries) {
                    if (Item.ParentPid == Parent) {
                        Descendants.append(Item.Pid);
                        Next.append(Item.Pid);
                    }
                }
            }
            Frontier = std::move(Next);
        }
    }

    // 深度优先: BFS 序列倒序 = 最深层先终止
    for (auto It = Descendants.rbegin(); It != Descendants.rend(); ++It) {
        HANDLE const Child = ::OpenProcess(
            PROCESS_TERMINATE, FALSE, static_cast<DWORD>(*It));
        if (Child != nullptr) {
            ::TerminateProcess(Child, 1);
            ::CloseHandle(Child);
        }
    }
    return terminate(true);
}

process_id process::pid() const noexcept {
    if (!ProcessState || ProcessState->ProcessHandle == nullptr) {
        return InvalidProcessId;
    }
    return ProcessState->Pid;
}

bool process::isRunning() const {
    if (!ProcessState || ProcessState->ProcessHandle == nullptr) {
        return false;
    }
    bool const Running = ::WaitForSingleObject(ProcessState->ProcessHandle, 0) == WAIT_TIMEOUT;
    if (!Running) {
        ProcessState->IsRunning = false; // 树内缓存状态同步
    }
    return Running;
}

process_id getSelfProcessId() noexcept {
    return static_cast<process_id>(::GetCurrentProcessId());
}

std::expected<io_result, platform_error> readStandardInputNonBlocking(
    std::span<std::byte> Buffer) {
    HANDLE const Handle = ::GetStdHandle(STD_INPUT_HANDLE);
    DWORD Available = 0;
    if (!::PeekNamedPipe(Handle, nullptr, 0, nullptr, &Available, nullptr)) {
        i32 const Error = static_cast<i32>(::GetLastError());
        if (Error == ERROR_BROKEN_PIPE) {
            return io_result{0, false, true};   // 写端全关 → EOF
        }
        return std::unexpected(impl::makeWin32Error(Error, "标准输入探测失败"));
    }
    if (Available == 0) {
        return io_result{0, true, false};   // 无数据
    }
    DWORD const Want = static_cast<DWORD>(std::min<usize>(
        Buffer.size(), std::numeric_limits<DWORD>::max()));
    DWORD Read = 0;
    if (!::ReadFile(Handle, Buffer.data(), Want, &Read, nullptr)) {
        return std::unexpected(impl::makeWin32Error(
            static_cast<i32>(::GetLastError()), "标准输入读取失败"));
    }
    if (Read == 0) {
        return io_result{0, false, true};
    }
    return io_result{Read, false, false};
}

bool armParentDeathSignal() noexcept {
    // Windows 无内核级"父进程死亡信号"机制; 存活判定由心跳与标准输入 EOF 兜底
    return false;
}

} // namespace pebble::infra::platform
