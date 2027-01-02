// linux/pipe.cpp —— Linux 匿名管道后端.
//
// 实现要点:
//   * 两端 fd 创建即 FD_CLOEXEC(pipe2), 子进程端经 posix_spawn
//     file_actions dup2 至标准流, exec 后多余副本自动关闭;
//   * 写端已关闭的管道 write 会触发 SIGPIPE: 写入前线程级屏蔽 SIGPIPE,
//     完成后恢复并消费在途信号, 不改变进程级信号处置;
//   * 非阻塞读: pipe2(O_NONBLOCK).
//
// 注意: 除 pipe2/O_NONBLOCK 差异外, 本文件与 apple/pipe.cpp 逻辑一致,
// 修改时请两边同步.

#if defined(__GLIBC__)
#  ifndef _GNU_SOURCE
#    define _GNU_SOURCE // pipe2
#  endif
#endif

#include <infrastructure/platform/reality/process/process.hpp>

#include <cerrno>
#include <csignal>
#include <ctime>
#include <span>

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>

#include <foundation/common.hpp>
#include <infrastructure/platform/reality/os/posix_support.hpp>

namespace pebble::infra::platform {

class pipe::platform_related_pipe {
public:
    i32 ReadFd{-1};
    i32 WriteFd{-1};
    bool NonBlockingRead{false};

    ~platform_related_pipe() {
        doClose();
    }

    void doClose() noexcept {
        if (ReadFd >= 0) {
            ::close(ReadFd);
            ReadFd = -1;
        }
        if (WriteFd >= 0) {
            ::close(WriteFd);
            WriteFd = -1;
        }
    }
};

pipe::pipe() noexcept = default;
pipe::~pipe() = default;
pipe::pipe(pipe&& Other) noexcept = default;
pipe& pipe::operator=(pipe&& Other) noexcept = default;

std::expected<pipe, platform_error> pipe::make(bool NonBlockingRead) {
    i32 Fds[2] = {-1, -1};
    i32 Flags = O_CLOEXEC;
    if (NonBlockingRead) {
        Flags |= O_NONBLOCK;
    }
    if (::pipe2(Fds, Flags) != 0) {
        return std::unexpected(impl::makePosixError(errno, "匿名管道创建失败"));
    }

    pipe Result;
    Result.PipeState = std::make_unique<platform_related_pipe>();
    Result.PipeState->ReadFd = Fds[0];
    Result.PipeState->WriteFd = Fds[1];
    Result.PipeState->NonBlockingRead = NonBlockingRead;
    return Result;
}

std::expected<io_result, platform_error> pipe::read(std::span<std::byte> Buffer) {
    if (!PipeState || PipeState->ReadFd < 0) {
        return std::unexpected(platform_error{EINVAL, "管道读端未打开"});
    }
    for (;;) {
        ssize_t const Transferred = ::read(PipeState->ReadFd, Buffer.data(), Buffer.size());
        if (Transferred >= 0) {
            if (Transferred == 0) {
                return io_result{0, false, true}; // EOF: 写端全关
            }
            return io_result{static_cast<usize>(Transferred), false, false};
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return io_result{0, true, false};
        }
        return std::unexpected(impl::makePosixError(errno, "管道读取失败"));
    }
}

std::expected<io_result, platform_error> pipe::write(std::span<std::byte const> Data) {
    if (!PipeState || PipeState->WriteFd < 0) {
        return std::unexpected(platform_error{EINVAL, "管道写端未打开"});
    }
    // 线程级屏蔽 SIGPIPE: 读端全关时 write 不再杀死本进程
    sigset_t BlockSet;
    sigset_t OldSet;
    ::sigemptyset(&BlockSet);
    ::sigaddset(&BlockSet, SIGPIPE);
    ::pthread_sigmask(SIG_BLOCK, &BlockSet, &OldSet);

    ssize_t Transferred = -1;
    i32 WriteError = 0;
    for (;;) {
        Transferred = ::write(PipeState->WriteFd, Data.data(), Data.size());
        if (Transferred >= 0 || errno != EINTR) {
            WriteError = errno;
            break;
        }
    }

    // 消费在途 SIGPIPE(若有), 并恢复原信号掩码
    if (Transferred < 0 && WriteError == EPIPE) {
        timespec const Zero{0, 0};
        ::sigtimedwait(&BlockSet, nullptr, &Zero);
    }
    ::pthread_sigmask(SIG_SETMASK, &OldSet, nullptr);

    if (Transferred < 0) {
        if (WriteError == EPIPE) {
            return io_result{0, false, true}; // 读端全关
        }
        return std::unexpected(impl::makePosixError(WriteError, "管道写入失败"));
    }
    return io_result{static_cast<usize>(Transferred), false, false};
}

void pipe::closeReadEnd() noexcept {
    if (!PipeState || PipeState->ReadFd < 0) {
        return;
    }
    ::close(PipeState->ReadFd);
    PipeState->ReadFd = -1;
}

void pipe::closeWriteEnd() noexcept {
    if (!PipeState || PipeState->WriteFd < 0) {
        return;
    }
    ::close(PipeState->WriteFd);
    PipeState->WriteFd = -1;
}

intptr_t pipe::obtainNativeReadHandle() const noexcept {
    return PipeState ? static_cast<intptr_t>(PipeState->ReadFd) : -1;
}

intptr_t pipe::obtainNativeWriteHandle() const noexcept {
    return PipeState ? static_cast<intptr_t>(PipeState->WriteFd) : -1;
}

bool pipe::isReadEndOpen() const noexcept {
    return PipeState && PipeState->ReadFd >= 0;
}

bool pipe::isWriteEndOpen() const noexcept {
    return PipeState && PipeState->WriteFd >= 0;
}

} // namespace pebble::infra::platform
