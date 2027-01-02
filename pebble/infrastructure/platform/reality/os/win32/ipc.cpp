// win32/ipc.cpp —— Windows IPC 后端: duplex_channel / wakeup / interprocess_mutex.
//
// 实现要点:
//   * 匿名通道对: 两个 CreatePipe 交叉组合(本端写 A→B, 读 B→A);
//   * 命名通道: 命名管道 "\\\\.\\pipe\\pebble.<name>", create 阻塞至客户端
//     connect(调用方应在另一侧并行连接);
//   * wakeup: Win32 命名自动复位事件 "Local\\pebble.<name>";
//   * interprocess_mutex: 命名互斥体, 名称由共享块路径 + 偏移派生,
//     创建/打开两侧语义一致.

#include <infrastructure/platform/reality/ipc/ipc.hpp>

#include <algorithm>
#include <chrono>
#include <limits>
#include <string>
#include <thread>
#include <utility>

#include <foundation/common.hpp>
#include <infrastructure/platform/reality/os/win32/win32_support.hpp>

namespace pebble::infra::platform {

class duplex_channel::platform_related_channel {
public:
    HANDLE ReadHandle{nullptr};
    HANDLE WriteHandle{nullptr};

    ~platform_related_channel() {
        doClose();
    }

    void doClose() noexcept {
        if (ReadHandle != nullptr) {
            ::CloseHandle(ReadHandle);
            ReadHandle = nullptr;
        }
        if (WriteHandle != nullptr && WriteHandle != ReadHandle) {
            ::CloseHandle(WriteHandle);
        }
        WriteHandle = nullptr;
    }
};

class wakeup::platform_related_wakeup {
public:
    HANDLE Handle{nullptr};

    ~platform_related_wakeup() {
        if (Handle != nullptr) {
            ::CloseHandle(Handle);
            Handle = nullptr;
        }
    }
};

class interprocess_mutex::platform_related_mutex {
public:
    HANDLE Handle{nullptr};

    ~platform_related_mutex() {
        if (Handle != nullptr) {
            ::CloseHandle(Handle);
            Handle = nullptr;
        }
    }
};

namespace {

std::wstring makePipeName(std::string_view Name) {
    return L"\\\\.\\pipe\\pebble." + impl::toWide(Name);
}

std::wstring makeWakeupName(std::string_view Name) {
    return L"Local\\pebble." + impl::toWide(Name);
}

/**
 * @brief 内核对象名清洗: 反斜杠在对象管理器里是目录分隔符, 文件路径等
 *        直接拼名会导致 ERROR_PATH_NOT_FOUND, 统一替换为 '_'.
 */
std::wstring sanitizeObjectName(std::string_view Name) {
    std::wstring Result;
    Result.reserve(Name.size());
    for (char const Character : Name) {
        bool const IsSafe = (Character >= 'a' && Character <= 'z')
                         || (Character >= 'A' && Character <= 'Z')
                         || (Character >= '0' && Character <= '9')
                         || Character == '.' || Character == '_' || Character == '-';
        Result.push_back(IsSafe ? static_cast<wchar_t>(Character) : L'_');
    }
    return Result;
}

std::wstring makeMutexName(shared_file_mapping const& Block, usize Offset) {
    return L"Local\\pebble." + sanitizeObjectName(Block.Name)
         + L".mutex." + std::to_wstring(Offset);
}

} // namespace

// ---- duplex_channel ----------------------------------------------------------

duplex_channel::duplex_channel() noexcept = default;
duplex_channel::~duplex_channel() = default;
duplex_channel::duplex_channel(duplex_channel&& Other) noexcept = default;
duplex_channel& duplex_channel::operator=(duplex_channel&& Other) noexcept = default;

std::expected<std::pair<duplex_channel, duplex_channel>, platform_error>
duplex_channel::makeAnonymousPair() {
    SECURITY_ATTRIBUTES Security{};
    Security.nLength = sizeof(Security);
    Security.bInheritHandle = FALSE;

    HANDLE AToBRead = nullptr;
    HANDLE AToBWrite = nullptr;
    HANDLE BToARead = nullptr;
    HANDLE BToAWrite = nullptr;
    if (!::CreatePipe(&AToBRead, &AToBWrite, &Security, 0)
        || !::CreatePipe(&BToARead, &BToAWrite, &Security, 0)) {
        i32 const Code = static_cast<i32>(::GetLastError());
        if (AToBRead) ::CloseHandle(AToBRead);
        if (AToBWrite) ::CloseHandle(AToBWrite);
        if (BToARead) ::CloseHandle(BToARead);
        if (BToAWrite) ::CloseHandle(BToAWrite);
        return std::unexpected(impl::makeWin32Error(Code, "通道对创建失败"));
    }

    duplex_channel A;
    A.ChannelState = std::make_unique<platform_related_channel>();
    A.ChannelState->ReadHandle = BToARead;   // 读来自 B 的数据
    A.ChannelState->WriteHandle = AToBWrite; // 写往 B

    duplex_channel B;
    B.ChannelState = std::make_unique<platform_related_channel>();
    B.ChannelState->ReadHandle = AToBRead;
    B.ChannelState->WriteHandle = BToAWrite;

    return std::pair<duplex_channel, duplex_channel>{std::move(A), std::move(B)};
}

std::expected<duplex_channel, platform_error> duplex_channel::create(std::string_view Name) {
    std::wstring const PipeName = makePipeName(Name);
    HANDLE const Pipe = ::CreateNamedPipeW(
        PipeName.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        1, 64 * 1024, 64 * 1024, 0, nullptr);
    if (Pipe == INVALID_HANDLE_VALUE) {
        return std::unexpected(impl::makeWin32Error(
            static_cast<i32>(::GetLastError()), "命名管道创建失败"));
    }
    if (!::ConnectNamedPipe(Pipe, nullptr)
        && ::GetLastError() != ERROR_PIPE_CONNECTED) {
        i32 const Code = static_cast<i32>(::GetLastError());
        ::CloseHandle(Pipe);
        return std::unexpected(impl::makeWin32Error(Code, "命名管道等待连接失败"));
    }

    duplex_channel Result;
    Result.ChannelState = std::make_unique<platform_related_channel>();
    Result.ChannelState->ReadHandle = Pipe;
    Result.ChannelState->WriteHandle = Pipe; // 命名管道单句柄双向
    return Result;
}

std::expected<duplex_channel, platform_error> duplex_channel::connect(std::string_view Name) {
    std::wstring const PipeName = makePipeName(Name);
    // 服务端可能尚未创建命名管道: 短重试(与 POSIX 行为对齐)
    auto const Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (;;) {
        HANDLE const Pipe = ::CreateFileW(
            PipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
            OPEN_EXISTING, 0, nullptr);
        if (Pipe != INVALID_HANDLE_VALUE) {
            DWORD Mode = PIPE_READMODE_BYTE | PIPE_WAIT;
            ::SetNamedPipeHandleState(Pipe, &Mode, nullptr, nullptr);

            duplex_channel Result;
            Result.ChannelState = std::make_unique<platform_related_channel>();
            Result.ChannelState->ReadHandle = Pipe;
            Result.ChannelState->WriteHandle = Pipe;
            return Result;
        }
        i32 const Code = static_cast<i32>(::GetLastError());
        if ((Code != ERROR_FILE_NOT_FOUND && Code != ERROR_PIPE_BUSY)
            || std::chrono::steady_clock::now() >= Deadline) {
            return std::unexpected(impl::makeWin32Error(Code, "命名管道连接失败"));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

std::expected<io_result, platform_error> duplex_channel::write(
    std::span<std::byte const> Data) {
    if (!ChannelState || ChannelState->WriteHandle == nullptr) {
        return std::unexpected(platform_error{ERROR_INVALID_HANDLE, "通道未打开"});
    }
    DWORD const Want = static_cast<DWORD>(std::min<usize>(
        Data.size(), std::numeric_limits<DWORD>::max()));
    if (Want == 0) {
        return io_result{0, false, false};
    }
    DWORD Transferred = 0;
    if (!::WriteFile(ChannelState->WriteHandle, Data.data(), Want, &Transferred, nullptr)) {
        i32 const Error = static_cast<i32>(::GetLastError());
        if (Error == ERROR_BROKEN_PIPE || Error == ERROR_NO_DATA) {
            return io_result{0, false, true};
        }
        return std::unexpected(impl::makeWin32Error(Error, "通道发送失败"));
    }
    return io_result{Transferred, false, false};
}

std::expected<io_result, platform_error> duplex_channel::read(std::span<std::byte> Buffer) {
    if (!ChannelState || ChannelState->ReadHandle == nullptr) {
        return std::unexpected(platform_error{ERROR_INVALID_HANDLE, "通道未打开"});
    }
    DWORD const Want = static_cast<DWORD>(std::min<usize>(
        Buffer.size(), std::numeric_limits<DWORD>::max()));
    if (Want == 0) {
        return io_result{0, false, false};
    }
    DWORD Transferred = 0;
    if (!::ReadFile(ChannelState->ReadHandle, Buffer.data(), Want, &Transferred, nullptr)) {
        i32 const Error = static_cast<i32>(::GetLastError());
        if (Error == ERROR_BROKEN_PIPE || Error == ERROR_HANDLE_EOF) {
            return io_result{0, false, true};
        }
        return std::unexpected(impl::makeWin32Error(Error, "通道接收失败"));
    }
    if (Transferred == 0) {
        return io_result{0, false, true};
    }
    return io_result{Transferred, false, false};
}

void duplex_channel::close() noexcept {
    if (ChannelState) {
        ChannelState->doClose();
    }
}

bool duplex_channel::isOpen() const noexcept {
    return ChannelState && ChannelState->ReadHandle != nullptr;
}

// ---- wakeup ------------------------------------------------------------------

wakeup::wakeup() noexcept = default;
wakeup::~wakeup() = default;
wakeup::wakeup(wakeup&& Other) noexcept = default;
wakeup& wakeup::operator=(wakeup&& Other) noexcept = default;

std::expected<wakeup, platform_error> wakeup::create(std::string_view Name) {
    std::wstring const WakeupName = makeWakeupName(Name);
    HANDLE const Handle = ::CreateEventW(nullptr, FALSE, FALSE, WakeupName.c_str());
    if (Handle == nullptr) {
        return std::unexpected(impl::makeWin32Error(
            static_cast<i32>(::GetLastError()), "命名唤醒对象创建失败"));
    }
    // 已存在(ERROR_ALREADY_EXISTS)时句柄同样有效, 语义同 open
    wakeup Result;
    Result.WakeupState = std::make_unique<platform_related_wakeup>();
    Result.WakeupState->Handle = Handle;
    return Result;
}

std::expected<wakeup, platform_error> wakeup::open(std::string_view Name) {
    std::wstring const WakeupName = makeWakeupName(Name);
    HANDLE const Handle = ::OpenEventW(
        SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, WakeupName.c_str());
    if (Handle == nullptr) {
        return std::unexpected(impl::makeWin32Error(
            static_cast<i32>(::GetLastError()), "命名唤醒对象打开失败"));
    }
    wakeup Result;
    Result.WakeupState = std::make_unique<platform_related_wakeup>();
    Result.WakeupState->Handle = Handle;
    return Result;
}

bool wakeup::signal() noexcept {
    if (!WakeupState || WakeupState->Handle == nullptr) {
        return false;
    }
    return ::SetEvent(WakeupState->Handle) != FALSE;
}

bool wakeup::wait(u64 TimeoutMilliseconds) noexcept {
    if (!WakeupState || WakeupState->Handle == nullptr) {
        return false;
    }
    DWORD const Timeout = TimeoutMilliseconds == InfiniteTimeoutMilliseconds
        ? INFINITE
        : static_cast<DWORD>(std::min<u64>(
            TimeoutMilliseconds, std::numeric_limits<DWORD>::max()));
    return ::WaitForSingleObject(WakeupState->Handle, Timeout) == WAIT_OBJECT_0;
}

bool wakeup::isOpen() const noexcept {
    return WakeupState && WakeupState->Handle != nullptr;
}

// ---- interprocess_mutex ------------------------------------------------------

interprocess_mutex::interprocess_mutex() noexcept = default;
interprocess_mutex::~interprocess_mutex() = default;
interprocess_mutex::interprocess_mutex(interprocess_mutex&& Other) noexcept = default;
interprocess_mutex& interprocess_mutex::operator=(interprocess_mutex&& Other) noexcept = default;

std::expected<interprocess_mutex, platform_error> interprocess_mutex::makeInBlock(
    shared_file_mapping& Block, usize Offset) {
    if (!Block.isOpen()) {
        return std::unexpected(platform_error{ERROR_INVALID_HANDLE, "共享块未打开"});
    }
    // Win32 互斥体虽不驻留共享块, 仍统一校验偏移契约(8 对齐且在块内),
    // 保证与 POSIX 语义一致
    if (Offset % 8 != 0 || Offset + 1 > Block.Size) {
        return std::unexpected(platform_error{ERROR_INVALID_PARAMETER, "互斥量偏移未对齐或越界"});
    }
    std::wstring const MutexName = makeMutexName(Block, Offset);
    HANDLE const Handle = ::CreateMutexW(nullptr, FALSE, MutexName.c_str());
    if (Handle == nullptr) {
        return std::unexpected(impl::makeWin32Error(
            static_cast<i32>(::GetLastError()), "命名互斥体创建失败"));
    }
    interprocess_mutex Result;
    Result.MutexState = std::make_unique<platform_related_mutex>();
    Result.MutexState->Handle = Handle;
    return Result;
}

std::expected<interprocess_mutex, platform_error> interprocess_mutex::openInBlock(
    shared_file_mapping& Block, usize Offset) {
    if (!Block.isOpen()) {
        return std::unexpected(platform_error{ERROR_INVALID_HANDLE, "共享块未打开"});
    }
    std::wstring const MutexName = makeMutexName(Block, Offset);
    HANDLE const Handle = ::OpenMutexW(
        SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, MutexName.c_str());
    if (Handle == nullptr) {
        return std::unexpected(impl::makeWin32Error(
            static_cast<i32>(::GetLastError()), "命名互斥体打开失败"));
    }
    interprocess_mutex Result;
    Result.MutexState = std::make_unique<platform_related_mutex>();
    Result.MutexState->Handle = Handle;
    return Result;
}

std::expected<interprocess_mutex, platform_error> interprocess_mutex::openOrCreateInBlock(
    shared_file_mapping& Block, usize Offset) {
    // Win32: 命名互斥体可能随创建方崩溃而销毁, CreateMutexW 已存在则复用,
    // 语义同 makeInBlock
    return makeInBlock(Block, Offset);
}

bool interprocess_mutex::lock() noexcept {
    if (!MutexState || MutexState->Handle == nullptr) {
        return false;
    }
    return ::WaitForSingleObject(MutexState->Handle, INFINITE) == WAIT_OBJECT_0;
}

bool interprocess_mutex::tryLock() noexcept {
    if (!MutexState || MutexState->Handle == nullptr) {
        return false;
    }
    return ::WaitForSingleObject(MutexState->Handle, 0) == WAIT_OBJECT_0;
}

void interprocess_mutex::unlock() noexcept {
    if (MutexState && MutexState->Handle != nullptr) {
        ::ReleaseMutex(MutexState->Handle);
    }
}

bool interprocess_mutex::isValid() const noexcept {
    return MutexState && MutexState->Handle != nullptr;
}

} // namespace pebble::infra::platform
