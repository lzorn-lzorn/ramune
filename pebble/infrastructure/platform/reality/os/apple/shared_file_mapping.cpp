// apple/shared_file_mapping.cpp —— macOS 文件映射后端.
//
// 语义约定(与 linux/shared_file_mapping.cpp 一致, 修改时请两边同步):
//   * 文件不存在则创建并扩展至 Size, 已存在时仅当实际尺寸小于 Size 才
//     扩展(绝不收缩 —— 其他进程可能已映射更大视图);
//   * openSharedFileMapping: 文件必须已存在且不小于 MinSize;
//   * 句柄哨兵用 InvalidHandle(fd 合法值可为 0).

#include <infrastructure/platform/reality/ipc/shared_file_mapping.hpp>

#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <foundation/common.hpp>
#include <infrastructure/platform/reality/os/posix_support.hpp>

namespace pebble::infra::platform {

std::expected<shared_file_mapping, platform_error> createSharedFileMapping(
    std::string const& Path, usize Size) {
    if (Size == 0) {
        return std::unexpected(platform_error{EINVAL, "映射尺寸必须大于 0"});
    }
    i32 const Fd = ::open(Path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (Fd < 0) {
        return std::unexpected(impl::makePosixError(errno, "IPC 文件打开/创建失败"));
    }

    struct stat Status {};
    if (::fstat(Fd, &Status) != 0) {
        i32 const Code = errno;
        ::close(Fd);
        return std::unexpected(impl::makePosixError(Code, "IPC 文件尺寸查询失败"));
    }
    if (static_cast<u64>(Status.st_size) < Size) {
        // 只扩展, 绝不收缩(其他进程可能已映射更大视图)
        if (::ftruncate(Fd, static_cast<off_t>(Size)) != 0) {
            i32 const Code = errno;
            ::close(Fd);
            return std::unexpected(impl::makePosixError(Code, "IPC 文件尺寸设置失败"));
        }
    }

    void* const Base = ::mmap(nullptr, Size, PROT_READ | PROT_WRITE, MAP_SHARED, Fd, 0);
    if (Base == MAP_FAILED) {
        i32 const Code = errno;
        ::close(Fd);
        return std::unexpected(impl::makePosixError(Code, "mmap 失败"));
    }
    return shared_file_mapping{Base, Size, static_cast<u64>(Fd),
                               shared_file_mapping::InvalidHandle, Path};
}

std::expected<shared_file_mapping, platform_error> openSharedFileMapping(
    std::string const& Path, usize MinSize) {
    i32 const Fd = ::open(Path.c_str(), O_RDWR | O_CLOEXEC);
    if (Fd < 0) {
        return std::unexpected(impl::makePosixError(errno, "IPC 文件打开失败"));
    }
    struct stat Status {};
    if (::fstat(Fd, &Status) != 0
        || static_cast<u64>(Status.st_size) < MinSize) {
        i32 const Code = errno;
        ::close(Fd);
        return std::unexpected(
            platform_error{Code, "IPC 文件尺寸不足(可能为旧版本残留)"});
    }
    void* const Base = ::mmap(nullptr, MinSize, PROT_READ | PROT_WRITE, MAP_SHARED, Fd, 0);
    if (Base == MAP_FAILED) {
        i32 const Code = errno;
        ::close(Fd);
        return std::unexpected(impl::makePosixError(Code, "mmap 失败"));
    }
    return shared_file_mapping{Base, MinSize, static_cast<u64>(Fd),
                               shared_file_mapping::InvalidHandle, Path};
}

void closeSharedFileMapping(shared_file_mapping& Mapping) noexcept {
    if (Mapping.Base != nullptr) {
        ::munmap(Mapping.Base, Mapping.Size);
    }
    if (Mapping.Handle0 != shared_file_mapping::InvalidHandle) {
        ::close(static_cast<i32>(Mapping.Handle0));
    }
    Mapping = {};
}

} // namespace pebble::infra::platform
