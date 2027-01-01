#include <cerrno>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <infrastructure/platform/os/os.hpp>
#include <infrastructure/platform/os/shared_file_mapping.hpp>
#include <foundation/common.hpp>
#include <foundation/containers/dynamic_array.hpp>

namespace{
std::string getPosixError(std::string_view Prefix) {
    return std::string(Prefix) + ": " + std::strerror(errno);
}
}

namespace pebble::infra::platform{
std::expected<shared_file_mapping, std::string> createSharedFileMapping(std::string const& Path, size_t Size,) {
    int const Fd = ::open(Path.c_str(), O_RDWR | O_CREAT, 0644);
    std::expected<shared_file_mapping, std::string> Ret;
    if (Fd < 0) [[unlikely]] {
        return std::unexpected(getPosixError("IPC 文件创建失败"));
    }
    if (::ftruncate(Fd, static_cast<off_t>(Size)) != 0) [[unlikely]] {
        ::close(Fd);
        return std::unexpected(getPosixError("IPC 文件尺寸设置失败"));
    }
    void* const Base = ::mmap(nullptr, Size, PROT_READ | PROT_WRITE, MAP_SHARED, Fd, 0);
    if (Base == MAP_FAILED) [[unlikely]] {
        ::close(Fd);
        return std::unexpected(getPosixError("mmap 失败"));
    }
    return shared_file_mapping(Base, Size, static_cast<u64>(Fd), 0);
}

std::expected<shared_file_mapping, std::string> openSharedFileMapping(std::string const& Path, size_t MinSize,) {
    int const Fd = ::open(Path.c_str(), O_RDWR);
    if (Fd < 0) {
        return std::unexpected(getPosixError("IPC 文件打开失败"));
    }
    struct stat Status {};
    if (::fstat(Fd, &Status) != 0 || static_cast<size_t>(Status.st_size) < MinSize) [[unlikely]] {
        ::close(Fd);
        return std::unexpected(getPosixError("IPC 文件尺寸不足(可能为旧版本残留)"));
    }
    void* const Base = ::mmap(nullptr, MinSize, PROT_READ | PROT_WRITE, MAP_SHARED, Fd, 0);
    if (Base == MAP_FAILED) [[unlikely]] {
        ::close(Fd);
        return std::unexpected(getPosixError("mmap 失败"));
    }
    return shared_file_mapping(Base, MinSize, static_cast<u64>(Fd), 0);
}

void closeSharedFileMapping(shared_file_mapping& Mapping) noexcept {
    if (Mapping.Base) {
        ::munmap(Mapping.Base, Mapping.Size);
    }
    if (Mapping.Handle0) {
        ::close(static_cast<int>(Mapping.Handle0));
    }
    Mapping = {};
}

}
