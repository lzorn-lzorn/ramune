// pipe_win32.cpp —— Windows 匿名管道后端.
//
// 实现要点:
//   * 两端句柄创建后立即清除 HANDLE_FLAG_INHERIT, 子进程端由 process::spawn
//     经 PROC_THREAD_ATTRIBUTE_HANDLE_LIST 白名单精确传递;
//   * 非阻塞读经 PeekNamedPipe 探测可用字节(匿名管道同样适用):
//     无数据 → WouldBlock, 写端全关 → EOF; 不用重叠 I/O, 无取消竞态.

#include <infrastructure/platform/reality/process/process.hpp>

#include <algorithm>
#include <limits>
#include <span>

#include <foundation/common.hpp>
#include <infrastructure/platform/reality/os/win32/win32_support.hpp>

namespace pebble::infra::platform {

class pipe::platform_related_pipe {
public:
    HANDLE ReadHandle{nullptr};
    HANDLE WriteHandle{nullptr};
    bool NonBlockingRead{false};

    ~platform_related_pipe() {
        doClose();
    }

    void doClose() noexcept {
        if (ReadHandle != nullptr) {
            ::CloseHandle(ReadHandle);
            ReadHandle = nullptr;
        }
        if (WriteHandle != nullptr) {
            ::CloseHandle(WriteHandle);
            WriteHandle = nullptr;
        }
    }
};

pipe::pipe() noexcept = default;
pipe::~pipe() = default;
pipe::pipe(pipe&& Other) noexcept = default;
pipe& pipe::operator=(pipe&& Other) noexcept = default;

std::expected<pipe, platform_error> pipe::make(bool NonBlockingRead) {
    SECURITY_ATTRIBUTES Security{};
    Security.nLength = sizeof(Security);
    Security.bInheritHandle = TRUE; // 实测: HANDLE_LIST 白名单要求句柄带继承标志

    HANDLE ReadHandle = nullptr;
    HANDLE WriteHandle = nullptr;
    if (!::CreatePipe(&ReadHandle, &WriteHandle, &Security, 0)) {
        return std::unexpected(impl::makeWin32Error(
            static_cast<i32>(::GetLastError()), "匿名管道创建失败"));
    }
    // 注意: 不在此清除 HANDLE_FLAG_INHERIT —— 本 Windows 实现中
    // PROC_THREAD_ATTRIBUTE_HANDLE_LIST 对不带继承标志的句柄报
    // ERROR_INVALID_PARAMETER; 实际继承范围由 spawn 的白名单精确控制,
    // 所有 CreateProcessW 调用点均走白名单, 不会发生意外继承.

    pipe Result;
    Result.PipeState = std::make_unique<platform_related_pipe>();
    Result.PipeState->ReadHandle = ReadHandle;
    Result.PipeState->WriteHandle = WriteHandle;
    Result.PipeState->NonBlockingRead = NonBlockingRead;
    return Result;
}

std::expected<io_result, platform_error> pipe::read(std::span<std::byte> Buffer) {
    if (!PipeState || PipeState->ReadHandle == nullptr) {
        return std::unexpected(platform_error{ERROR_INVALID_HANDLE, "管道读端未打开"});
    }
    DWORD const Want = static_cast<DWORD>(std::min<usize>(
        Buffer.size(), std::numeric_limits<DWORD>::max()));
    if (Want == 0) {
        return io_result{0, false, false};
    }

    if (PipeState->NonBlockingRead) {
        // 探测可用字节与写端关闭状态(匿名管道同样适用 PeekNamedPipe)
        DWORD Available = 0;
        if (!::PeekNamedPipe(PipeState->ReadHandle, nullptr, 0, nullptr,
                             &Available, nullptr)) {
            i32 const Error = static_cast<i32>(::GetLastError());
            if (Error == ERROR_BROKEN_PIPE) {
                return io_result{0, false, true}; // 写端全关 → EOF
            }
            return std::unexpected(impl::makeWin32Error(Error, "管道探测失败"));
        }
        if (Available == 0) {
            return io_result{0, true, false}; // 无数据
        }
    }

    DWORD Transferred = 0;
    if (!::ReadFile(PipeState->ReadHandle, Buffer.data(), Want, &Transferred, nullptr)) {
        i32 const Error = static_cast<i32>(::GetLastError());
        if (Error == ERROR_BROKEN_PIPE || Error == ERROR_HANDLE_EOF) {
            return io_result{0, false, true};
        }
        return std::unexpected(impl::makeWin32Error(Error, "管道读取失败"));
    }
    if (Transferred == 0) {
        return io_result{0, false, true};
    }
    return io_result{Transferred, false, false};
}

std::expected<io_result, platform_error> pipe::write(std::span<std::byte const> Data) {
    if (!PipeState || PipeState->WriteHandle == nullptr) {
        return std::unexpected(platform_error{ERROR_INVALID_HANDLE, "管道写端未打开"});
    }
    DWORD const Want = static_cast<DWORD>(std::min<usize>(
        Data.size(), std::numeric_limits<DWORD>::max()));
    if (Want == 0) {
        return io_result{0, false, false};
    }
    DWORD Transferred = 0;
    if (!::WriteFile(PipeState->WriteHandle, Data.data(), Want, &Transferred, nullptr)) {
        i32 const Error = static_cast<i32>(::GetLastError());
        if (Error == ERROR_BROKEN_PIPE || Error == ERROR_NO_DATA) {
            return io_result{0, false, true};
        }
        return std::unexpected(impl::makeWin32Error(Error, "管道写入失败"));
    }
    return io_result{Transferred, false, false};
}

void pipe::closeReadEnd() noexcept {
    if (!PipeState || PipeState->ReadHandle == nullptr) {
        return;
    }
    ::CloseHandle(PipeState->ReadHandle);
    PipeState->ReadHandle = nullptr;
}

void pipe::closeWriteEnd() noexcept {
    if (!PipeState || PipeState->WriteHandle == nullptr) {
        return;
    }
    ::CloseHandle(PipeState->WriteHandle);
    PipeState->WriteHandle = nullptr;
}

intptr_t pipe::obtainNativeReadHandle() const noexcept {
    return PipeState ? reinterpret_cast<intptr_t>(PipeState->ReadHandle) : 0;
}

intptr_t pipe::obtainNativeWriteHandle() const noexcept {
    return PipeState ? reinterpret_cast<intptr_t>(PipeState->WriteHandle) : 0;
}

bool pipe::isReadEndOpen() const noexcept {
    return PipeState && PipeState->ReadHandle != nullptr;
}

bool pipe::isWriteEndOpen() const noexcept {
    return PipeState && PipeState->WriteHandle != nullptr;
}

} // namespace pebble::infra::platform
