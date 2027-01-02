// win32_support.hpp —— Win32 后端共享助手(内部头文件, 不对外).
//
// 定位: 各 *_win32.cpp 实现共用的 UTF-8/UTF-16 转换、Win32 错误文本、
// 命令行引号规则与句柄继承辅助. 仅被 impl/ 内的源文件包含.

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif

#include <windows.h>

#include <string>
#include <string_view>

#include <foundation/containers/dynamic_array.hpp>
#include <foundation/type.hpp>
#include <infrastructure/platform/os/common.hpp>

namespace pebble::infra::platform::impl {

/**
 * @brief UTF-8 → UTF-16(转换失败返回空串).
 */
inline std::wstring toWide(std::string_view Text) {
    if (Text.empty()) {
        return {};
    }
    i32 const Count = ::MultiByteToWideChar(CP_UTF8, 0, Text.data(),
                                            static_cast<i32>(Text.size()),
                                            nullptr, 0);
    if (Count <= 0) {
        return {};
    }
    std::wstring Result(static_cast<size_t>(Count), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<i32>(Text.size()),
                          Result.data(), Count);
    return Result;
}

/**
 * @brief UTF-16 → UTF-8(转换失败返回空串).
 */
inline std::string toUtf8(std::wstring_view Text) {
    if (Text.empty()) {
        return {};
    }
    i32 const Count = ::WideCharToMultiByte(CP_UTF8, 0, Text.data(),
                                            static_cast<i32>(Text.size()),
                                            nullptr, 0, nullptr, nullptr);
    if (Count <= 0) {
        return {};
    }
    std::string Result(static_cast<size_t>(Count), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, Text.data(), static_cast<i32>(Text.size()),
                          Result.data(), Count, nullptr, nullptr);
    return Result;
}

/**
 * @brief 构造 Win32 platform_error(带 FormatMessage 系统文本).
 */
inline platform_error makeWin32Error(i32 Code, std::string_view Prefix) {
    wchar_t* Buffer = nullptr;
    DWORD const Length = ::FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM
            | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, static_cast<DWORD>(Code),
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<wchar_t*>(&Buffer), 0, nullptr);
    std::string Detail;
    if (Buffer != nullptr) {
        Detail = toUtf8(std::wstring_view(Buffer, Length));
        ::LocalFree(Buffer);
    }
    while (!Detail.empty() && (Detail.back() == '\n' || Detail.back() == '\r')) {
        Detail.pop_back();
    }
    std::string What(Prefix);
    if (!Detail.empty()) {
        What += ": ";
        What += Detail;
    }
    What += " (";
    What += std::to_string(Code);
    What += ")";
    return platform_error{Code, std::move(What)};
}

/**
 * @brief 按 MSVC CRT 规则为单个参数加引号(反斜杠 + 引号转义).
 */
inline std::wstring quoteArgv(std::wstring_view Argument) {
    if (Argument.empty()) {
        return L"\"\"";
    }
    if (Argument.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) {
        return std::wstring(Argument);
    }
    std::wstring Result;
    Result.push_back(L'"');
    size_t Backslashes = 0;
    for (wchar_t const Character : Argument) {
        if (Character == L'\\') {
            ++Backslashes;
        } else if (Character == L'"') {
            Result.append(Backslashes * 2 + 1, L'\\');
            Result.push_back(L'"');
            Backslashes = 0;
        } else {
            Result.append(Backslashes, L'\\');
            Backslashes = 0;
            Result.push_back(Character);
        }
    }
    Result.append(Backslashes * 2, L'\\');
    Result.push_back(L'"');
    return Result;
}

/**
 * @brief 拼接完整命令行: 可执行文件 + 各参数.
 */
inline std::wstring buildCommandLine(
    std::string const& Executable,
    foundation::dynamic_array<std::string> const& Arguments) {
    std::wstring Result = quoteArgv(toWide(Executable));
    for (std::string const& Argument : Arguments) {
        Result.push_back(L' ');
        Result += quoteArgv(toWide(Argument));
    }
    return Result;
}

/**
 * @brief 构造子进程环境块("K=V\0K=V\0\0", UTF-16).
 */
inline std::wstring buildEnvironmentBlock(
    foundation::dynamic_array<std::pair<std::string, std::string>> const& Environment) {
    std::wstring Result;
    for (auto const& [Key, Value] : Environment) {
        Result += toWide(Key);
        Result.push_back(L'=');
        Result += toWide(Value);
        Result.push_back(L'\0');
    }
    Result.push_back(L'\0');
    return Result;
}

/**
 * @brief FILETIME → u64(100ns 刻度).
 */
inline u64 fileTimeToU64(FILETIME const& Time) noexcept {
    return (static_cast<u64>(Time.dwHighDateTime) << 32)
         | static_cast<u64>(Time.dwLowDateTime);
}

} // namespace pebble::infra::platform::impl
