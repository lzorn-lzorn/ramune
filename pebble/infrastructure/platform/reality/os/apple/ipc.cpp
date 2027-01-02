// apple/ipc.cpp —— macOS IPC 后端: duplex_channel / wakeup / interprocess_mutex.
//
// 实现要点:
//   * 匿名通道对: socketpair(AF_UNIX, SOCK_STREAM), 两端等价
//     (macOS 无 SOCK_CLOEXEC, 统一 fcntl(FD_CLOEXEC));
//   * 命名通道: Unix domain socket 驻留临时目录, create 阻塞 accept,
//     connect 在服务端未就绪时短重试(约 5 秒窗口);
//   * wakeup: POSIX 命名信号量(自动复位语义近似: 一次 signal 唤醒一个等待者);
//   * interprocess_mutex: pthread_mutex_t 驻留共享块(PROCESS_SHARED + ROBUST),
//     持锁方崩溃后下一持锁方收到 EOWNERDEAD, 修复后返回 true, 调用方须自行
//     校验受保护数据完整性.
//
// 注意: 除 FD_CLOEXEC 设置方式外, 本文件与 linux/ipc.cpp 逻辑一致,
// 修改时请两边同步.

#include <infrastructure/platform/reality/ipc/ipc.hpp>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <new>
#include <string>
#include <thread>
#include <utility>

#include <fcntl.h>
#include <pthread.h>
#include <semaphore.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <foundation/common.hpp>
#include <infrastructure/platform/reality/os/posix_support.hpp>

namespace pebble::infra::platform {

class duplex_channel::platform_related_channel {
public:
    i32 Socket{-1};

    ~platform_related_channel() {
        doClose();
    }

    void doClose() noexcept {
        if (Socket >= 0) {
            ::close(Socket);
            Socket = -1;
        }
    }
};

class wakeup::platform_related_wakeup {
public:
    sem_t* Semaphore{SEM_FAILED};
    bool IsCreator{false};
    std::string Name;

    ~platform_related_wakeup() {
        doClose();
    }

    void doClose() noexcept {
        if (Semaphore != SEM_FAILED) {
            ::sem_close(Semaphore);
            Semaphore = SEM_FAILED;
        }
        if (IsCreator && !Name.empty()) {
            ::sem_unlink(Name.c_str());
            IsCreator = false;
        }
    }
};

class interprocess_mutex::platform_related_mutex {
public:
    pthread_mutex_t* Mutex{nullptr};
    bool IsCreator{false};
    // 互斥量生命周期跟随共享块, 析构不销毁
};

namespace {

/**
 * @brief 命名信号量的最终名字.
 * @note macOS 信号量名上限 PSEMNAMLEN(31, 含 '/' 与结尾 '\0'), 过长名字
 *       会令 sem_open 直接失败; 此处压缩为 "前缀 + FNV-1a 哈希后缀"
 *       (双方同函数派生, 结果确定一致).
 */
std::string makeSemaphoreName(std::string_view Name) {
    constexpr usize MaxSemaphoreName = 31; // macOS PSEMNAMLEN
    std::string const Cleaned = "/pebble." + impl::sanitizeName(Name);
    if (Cleaned.size() < MaxSemaphoreName) {
        return Cleaned;
    }
    // FNV-1a 32 位: 确定性哈希(不依赖 std::hash 实现), 保唯一性
    u32 Hash = 2166136261u;
    for (char const Character : Cleaned) {
        Hash ^= static_cast<u8>(Character);
        Hash *= 16777619u;
    }
    char Suffix[16]{};
    std::snprintf(Suffix, sizeof(Suffix), "-%08x", Hash);
    return "/pebble." + std::string(Suffix);
}

/**
 * @brief Unix domain socket 路径.
 */
std::string makeSocketPath(std::string_view Name) {
    return impl::tempDirectory() + "/pebble-" + impl::sanitizeName(Name) + ".sock";
}

/**
 * @brief 设置 FD_CLOEXEC(macOS 无 SOCK_CLOEXEC).
 */
bool setCloexec(i32 Fd) noexcept {
    return ::fcntl(Fd, F_SETFD, FD_CLOEXEC) == 0;
}

} // namespace

// ---- duplex_channel ----------------------------------------------------------

duplex_channel::duplex_channel() noexcept = default;
duplex_channel::~duplex_channel() = default;
duplex_channel::duplex_channel(duplex_channel&& Other) noexcept = default;
duplex_channel& duplex_channel::operator=(duplex_channel&& Other) noexcept = default;

std::expected<std::pair<duplex_channel, duplex_channel>, platform_error>
duplex_channel::makeAnonymousPair() {
    i32 Fds[2] = {-1, -1};
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, Fds) != 0) {
        return std::unexpected(impl::makePosixError(errno, "通道对创建失败"));
    }
    setCloexec(Fds[0]);
    setCloexec(Fds[1]);

    duplex_channel A;
    A.ChannelState = std::make_unique<platform_related_channel>();
    A.ChannelState->Socket = Fds[0];

    duplex_channel B;
    B.ChannelState = std::make_unique<platform_related_channel>();
    B.ChannelState->Socket = Fds[1];

    return std::pair<duplex_channel, duplex_channel>{std::move(A), std::move(B)};
}

std::expected<duplex_channel, platform_error> duplex_channel::create(std::string_view Name) {
    std::string const Path = makeSocketPath(Name);
    i32 const Listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (Listener < 0) {
        return std::unexpected(impl::makePosixError(errno, "监听套接字创建失败"));
    }
    setCloexec(Listener);

    sockaddr_un Address{};
    Address.sun_family = AF_UNIX;
    if (Path.size() + 1 > sizeof(Address.sun_path)) {
        ::close(Listener);
        return std::unexpected(platform_error{ENAMETOOLONG, "通道路径过长"});
    }
    std::memcpy(Address.sun_path, Path.c_str(), Path.size() + 1);
    ::unlink(Path.c_str()); // 清理上次运行遗留

    if (::bind(Listener, reinterpret_cast<sockaddr*>(&Address), sizeof(Address)) != 0
        || ::listen(Listener, 4) != 0) {
        i32 const Code = errno;
        ::close(Listener);
        return std::unexpected(impl::makePosixError(Code, "监听套接字绑定失败"));
    }
    i32 const Accepted = ::accept(Listener, nullptr, nullptr);
    i32 const AcceptError = errno;
    ::close(Listener);
    if (Accepted < 0) {
        return std::unexpected(impl::makePosixError(AcceptError, "通道接受连接失败"));
    }
    setCloexec(Accepted);

    duplex_channel Result;
    Result.ChannelState = std::make_unique<platform_related_channel>();
    Result.ChannelState->Socket = Accepted;
    return Result;
}

std::expected<duplex_channel, platform_error> duplex_channel::connect(std::string_view Name) {
    std::string const Path = makeSocketPath(Name);
    auto const Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (;;) {
        i32 const Socket = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (Socket < 0) {
            return std::unexpected(impl::makePosixError(errno, "连接套接字创建失败"));
        }
        setCloexec(Socket);

        sockaddr_un Address{};
        Address.sun_family = AF_UNIX;
        if (Path.size() + 1 > sizeof(Address.sun_path)) {
            ::close(Socket);
            return std::unexpected(platform_error{ENAMETOOLONG, "通道路径过长"});
        }
        std::memcpy(Address.sun_path, Path.c_str(), Path.size() + 1);

        if (::connect(Socket, reinterpret_cast<sockaddr*>(&Address), sizeof(Address)) == 0) {
            duplex_channel Result;
            Result.ChannelState = std::make_unique<platform_related_channel>();
            Result.ChannelState->Socket = Socket;
            return Result;
        }
        i32 const Code = errno;
        ::close(Socket);
        // 服务端未就绪: 短重试; 其他错误直接失败
        if (Code != ECONNREFUSED && Code != ENOENT
            || std::chrono::steady_clock::now() >= Deadline) {
            return std::unexpected(impl::makePosixError(Code, "通道连接失败"));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

std::expected<io_result, platform_error> duplex_channel::write(
    std::span<std::byte const> Data) {
    if (!ChannelState || ChannelState->Socket < 0) {
        return std::unexpected(platform_error{EINVAL, "通道未打开"});
    }
    for (;;) {
        ssize_t const Transferred = ::send(
            ChannelState->Socket, Data.data(), Data.size(), MSG_NOSIGNAL);
        if (Transferred >= 0) {
            return io_result{static_cast<usize>(Transferred), false, false};
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EPIPE || errno == ECONNRESET) {
            return io_result{0, false, true}; // 对端已关闭
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return io_result{0, true, false};
        }
        return std::unexpected(impl::makePosixError(errno, "通道发送失败"));
    }
}

std::expected<io_result, platform_error> duplex_channel::read(std::span<std::byte> Buffer) {
    if (!ChannelState || ChannelState->Socket < 0) {
        return std::unexpected(platform_error{EINVAL, "通道未打开"});
    }
    for (;;) {
        ssize_t const Transferred = ::recv(
            ChannelState->Socket, Buffer.data(), Buffer.size(), 0);
        if (Transferred > 0) {
            return io_result{static_cast<usize>(Transferred), false, false};
        }
        if (Transferred == 0) {
            return io_result{0, false, true}; // 对端 orderly shutdown
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return io_result{0, true, false};
        }
        return std::unexpected(impl::makePosixError(errno, "通道接收失败"));
    }
}

void duplex_channel::close() noexcept {
    if (ChannelState) {
        ChannelState->doClose();
    }
}

bool duplex_channel::isOpen() const noexcept {
    return ChannelState && ChannelState->Socket >= 0;
}

// ---- wakeup ------------------------------------------------------------------

wakeup::wakeup() noexcept = default;
wakeup::~wakeup() = default;
wakeup::wakeup(wakeup&& Other) noexcept = default;
wakeup& wakeup::operator=(wakeup&& Other) noexcept = default;

std::expected<wakeup, platform_error> wakeup::create(std::string_view Name) {
    std::string const SemaphoreName = makeSemaphoreName(Name);
    // O_EXCL 精确判定创建者: 已存在则降级为打开(IsCreator=false),
    // 保证 sem_unlink 只由真正的创建方执行, 监督方重复 create 幂等
    sem_t* Semaphore = ::sem_open(SemaphoreName.c_str(), O_CREAT | O_EXCL, 0600, 0);
    bool IsCreator = Semaphore != SEM_FAILED;
    if (!IsCreator) {
        i32 const Code = errno;
        if (Code == EEXIST) {
            Semaphore = ::sem_open(SemaphoreName.c_str(), 0);
        }
        if (Semaphore == SEM_FAILED) {
            return std::unexpected(impl::makePosixError(Code, "命名信号量打开失败"));
        }
    }

    wakeup Result;
    Result.WakeupState = std::make_unique<platform_related_wakeup>();
    Result.WakeupState->Semaphore = Semaphore;
    Result.WakeupState->IsCreator = IsCreator;
    Result.WakeupState->Name = std::move(SemaphoreName);
    return Result;
}

std::expected<wakeup, platform_error> wakeup::open(std::string_view Name) {
    std::string const SemaphoreName = makeSemaphoreName(Name);
    sem_t* const Semaphore = ::sem_open(SemaphoreName.c_str(), 0);
    if (Semaphore == SEM_FAILED) {
        return std::unexpected(impl::makePosixError(errno, "命名信号量打开失败"));
    }
    wakeup Result;
    Result.WakeupState = std::make_unique<platform_related_wakeup>();
    Result.WakeupState->Semaphore = Semaphore;
    Result.WakeupState->IsCreator = false;
    Result.WakeupState->Name = SemaphoreName;
    return Result;
}

bool wakeup::signal() noexcept {
    if (!WakeupState || WakeupState->Semaphore == SEM_FAILED) {
        return false;
    }
    return ::sem_post(WakeupState->Semaphore) == 0;
}

bool wakeup::wait(u64 TimeoutMilliseconds) noexcept {
    if (!WakeupState || WakeupState->Semaphore == SEM_FAILED) {
        return false;
    }
    if (TimeoutMilliseconds == InfiniteTimeoutMilliseconds) {
        while (::sem_wait(WakeupState->Semaphore) != 0) {
            if (errno != EINTR) {
                return false;
            }
        }
        return true;
    }
    auto const Deadline = std::chrono::steady_clock::now()
        + std::chrono::milliseconds(TimeoutMilliseconds);
    timespec const Nap{0, 2'000'000}; // 2ms
    for (;;) {
        if (::sem_trywait(WakeupState->Semaphore) == 0) {
            return true;
        }
        if (errno != EAGAIN) {
            return false;
        }
        if (std::chrono::steady_clock::now() >= Deadline) {
            return false;
        }
        ::nanosleep(&Nap, nullptr);
    }
}

bool wakeup::isOpen() const noexcept {
    return WakeupState && WakeupState->Semaphore != SEM_FAILED;
}

// ---- interprocess_mutex ------------------------------------------------------

interprocess_mutex::interprocess_mutex() noexcept = default;
interprocess_mutex::~interprocess_mutex() = default;
interprocess_mutex::interprocess_mutex(interprocess_mutex&& Other) noexcept = default;
interprocess_mutex& interprocess_mutex::operator=(interprocess_mutex&& Other) noexcept = default;

std::expected<interprocess_mutex, platform_error> interprocess_mutex::makeInBlock(
    shared_file_mapping& Block, usize Offset) {
    if (!Block.isOpen()) {
        return std::unexpected(platform_error{EINVAL, "共享块未打开"});
    }
    if (Offset % alignof(pthread_mutex_t) != 0
        || Offset + sizeof(pthread_mutex_t) > Block.Size) {
        return std::unexpected(platform_error{EINVAL, "互斥量偏移未对齐或越界"});
    }
    auto* Mutex = new (static_cast<std::byte*>(Block.Base) + Offset) pthread_mutex_t;

    pthread_mutexattr_t Attr;
    ::pthread_mutexattr_init(&Attr);
    ::pthread_mutexattr_setpshared(&Attr, PTHREAD_PROCESS_SHARED);
#if defined(PTHREAD_MUTEX_ROBUST)
    ::pthread_mutexattr_setrobust(&Attr, PTHREAD_MUTEX_ROBUST);
#endif
    i32 const InitResult = ::pthread_mutex_init(Mutex, &Attr);
    ::pthread_mutexattr_destroy(&Attr);
    if (InitResult != 0) {
        return std::unexpected(impl::makePosixError(InitResult, "互斥量初始化失败"));
    }

    interprocess_mutex Result;
    Result.MutexState = std::make_unique<platform_related_mutex>();
    Result.MutexState->Mutex = Mutex;
    Result.MutexState->IsCreator = true;
    return Result;
}

std::expected<interprocess_mutex, platform_error> interprocess_mutex::openInBlock(
    shared_file_mapping& Block, usize Offset) {
    if (!Block.isOpen()) {
        return std::unexpected(platform_error{EINVAL, "共享块未打开"});
    }
    if (Offset % alignof(pthread_mutex_t) != 0
        || Offset + sizeof(pthread_mutex_t) > Block.Size) {
        return std::unexpected(platform_error{EINVAL, "互斥量偏移未对齐或越界"});
    }
    interprocess_mutex Result;
    Result.MutexState = std::make_unique<platform_related_mutex>();
    Result.MutexState->Mutex = reinterpret_cast<pthread_mutex_t*>(
        static_cast<std::byte*>(Block.Base) + Offset);
    Result.MutexState->IsCreator = false;
    return Result;
}

std::expected<interprocess_mutex, platform_error> interprocess_mutex::openOrCreateInBlock(
    shared_file_mapping& Block, usize Offset) {
    // POSIX: 互斥量驻留共享块, 生命周期跟随块(块不亡锁不亡), 语义同 openInBlock
    return openInBlock(Block, Offset);
}

bool interprocess_mutex::lock() noexcept {
    if (!MutexState || MutexState->Mutex == nullptr) {
        return false;
    }
    i32 const Result = ::pthread_mutex_lock(MutexState->Mutex);
    if (Result == EOWNERDEAD) {
        // 前持锁者崩溃: 修复锁状态后继续, 受保护数据完整性由调用方校验.
        // 仅支持 ROBUST 互斥量的平台会走到此处; macOS 无该扩展(创建时未
        // 置 ROBUST 属性), EOWNERDEAD 不可达, 保守按失败处理.
#if defined(PTHREAD_MUTEX_ROBUST)
        ::pthread_mutex_consistent(MutexState->Mutex);
        return true;
#else
        return false;
#endif
    }
    return Result == 0;
}

bool interprocess_mutex::tryLock() noexcept {
    if (!MutexState || MutexState->Mutex == nullptr) {
        return false;
    }
    i32 const Result = ::pthread_mutex_trylock(MutexState->Mutex);
    if (Result == EOWNERDEAD) {
#if defined(PTHREAD_MUTEX_ROBUST)
        ::pthread_mutex_consistent(MutexState->Mutex);
        return true;
#else
        return false;
#endif
    }
    return Result == 0;
}

void interprocess_mutex::unlock() noexcept {
    if (MutexState && MutexState->Mutex != nullptr) {
        ::pthread_mutex_unlock(MutexState->Mutex);
    }
}

bool interprocess_mutex::isValid() const noexcept {
    return MutexState && MutexState->Mutex != nullptr;
}

} // namespace pebble::infra::platform
