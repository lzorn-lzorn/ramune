// shared_file_mapping_win32.cpp —— Windows 文件映射后端.
//
// 实现要点:
//   * create 采用 OPEN_ALWAYS, 已存在文件仅当实际尺寸小于 Size 时扩展
//     (绝不收缩 —— 其他进程可能已映射更大视图);
//   * 映射句柄与文件句柄独立管理, closeSharedFileMapping 幂等.

#include <infrastructure/platform/reality/ipc/shared_file_mapping.hpp>

#include <infrastructure/platform/reality/os/win32/win32_support.hpp>

namespace pebble::infra::platform {

std::expected<shared_file_mapping, platform_error> createSharedFileMapping(
    std::string const& Path, usize Size) {
    if (Size == 0) {
        return std::unexpected(
            platform_error{ERROR_INVALID_PARAMETER, "映射尺寸必须大于 0"});
    }
    std::wstring const WidePath = impl::toWide(Path);
    HANDLE const File = ::CreateFileW(
        WidePath.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (File == INVALID_HANDLE_VALUE) {
        return std::unexpected(impl::makeWin32Error(
            static_cast<i32>(::GetLastError()), "IPC 文件打开/创建失败"));
    }

    LARGE_INTEGER ExistingSize{};
    if (!::GetFileSizeEx(File, &ExistingSize)) {
        i32 const Code = static_cast<i32>(::GetLastError());
        ::CloseHandle(File);
        return std::unexpected(impl::makeWin32Error(Code, "IPC 文件尺寸查询失败"));
    }
    if (static_cast<u64>(ExistingSize.QuadPart) < Size) {
        // 只扩展, 绝不收缩
        LARGE_INTEGER NewSize{};
        NewSize.QuadPart = static_cast<LONGLONG>(Size);
        if (!::SetFilePointerEx(File, NewSize, nullptr, FILE_BEGIN)
            || !::SetEndOfFile(File)) {
            i32 const Code = static_cast<i32>(::GetLastError());
            ::CloseHandle(File);
            return std::unexpected(impl::makeWin32Error(Code, "IPC 文件尺寸设置失败"));
        }
    }

    HANDLE const Mapping = ::CreateFileMappingW(File, nullptr, PAGE_READWRITE, 0, 0, nullptr);
    if (Mapping == nullptr) {
        i32 const Code = static_cast<i32>(::GetLastError());
        ::CloseHandle(File);
        return std::unexpected(impl::makeWin32Error(Code, "文件映射创建失败"));
    }
    void* const Base = ::MapViewOfFile(Mapping, FILE_MAP_ALL_ACCESS, 0, 0, Size);
    if (Base == nullptr) {
        i32 const Code = static_cast<i32>(::GetLastError());
        ::CloseHandle(Mapping);
        ::CloseHandle(File);
        return std::unexpected(impl::makeWin32Error(Code, "映射视图创建失败"));
    }
    return shared_file_mapping{Base, Size, reinterpret_cast<u64>(Mapping),
                               reinterpret_cast<u64>(File), Path};
}

std::expected<shared_file_mapping, platform_error> openSharedFileMapping(
    std::string const& Path, usize MinSize) {
    std::wstring const WidePath = impl::toWide(Path);
    HANDLE const File = ::CreateFileW(
        WidePath.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (File == INVALID_HANDLE_VALUE) {
        return std::unexpected(impl::makeWin32Error(
            static_cast<i32>(::GetLastError()), "IPC 文件打开失败"));
    }
    LARGE_INTEGER ExistingSize{};
    if (!::GetFileSizeEx(File, &ExistingSize)
        || static_cast<u64>(ExistingSize.QuadPart) < MinSize) {
        i32 const Code = static_cast<i32>(::GetLastError());
        ::CloseHandle(File);
        return std::unexpected(
            platform_error{Code, "IPC 文件尺寸不足(可能为旧版本残留)"});
    }
    HANDLE const Mapping = ::CreateFileMappingW(File, nullptr, PAGE_READWRITE, 0, 0, nullptr);
    if (Mapping == nullptr) {
        i32 const Code = static_cast<i32>(::GetLastError());
        ::CloseHandle(File);
        return std::unexpected(impl::makeWin32Error(Code, "文件映射打开失败"));
    }
    void* const Base = ::MapViewOfFile(Mapping, FILE_MAP_ALL_ACCESS, 0, 0, MinSize);
    if (Base == nullptr) {
        i32 const Code = static_cast<i32>(::GetLastError());
        ::CloseHandle(Mapping);
        ::CloseHandle(File);
        return std::unexpected(impl::makeWin32Error(Code, "映射视图创建失败"));
    }
    return shared_file_mapping{Base, MinSize, reinterpret_cast<u64>(Mapping),
                               reinterpret_cast<u64>(File), Path};
}

void closeSharedFileMapping(shared_file_mapping& Mapping) noexcept {
    if (Mapping.Base != nullptr) {
        ::UnmapViewOfFile(Mapping.Base);
    }
    if (Mapping.Handle0 != shared_file_mapping::InvalidHandle) {
        ::CloseHandle(reinterpret_cast<HANDLE>(Mapping.Handle0));
    }
    if (Mapping.Handle1 != shared_file_mapping::InvalidHandle) {
        ::CloseHandle(reinterpret_cast<HANDLE>(Mapping.Handle1));
    }
    Mapping = {};
}

} // namespace pebble::infra::platform
