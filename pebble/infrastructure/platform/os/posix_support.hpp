// posix_support.hpp —— POSIX 后端共享助手(内部头文件, 不对外).
//
// 定位: 各 *_posix.cpp 实现共用的 errno 错误文本、命名对象字符清洗、
// 临时目录路径. 仅被 impl/ 内的源文件包含(Linux 与 macOS 共用).

#pragma once

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

#include <infrastructure/platform/os/common.hpp>

namespace pebble::infra::platform::impl {

/**
 * @brief 构造 POSIX platform_error(带 strerror 文本).
 */
inline platform_error makePosixError(i32 Code, std::string_view Prefix) {
    std::string What(Prefix);
    What += ": ";
    What += std::strerror(Code);
    What += " (";
    What += std::to_string(Code);
    What += ")";
    return platform_error{Code, std::move(What)};
}

/**
 * @brief 清洗命名对象名字: 仅保留 [A-Za-z0-9_.-], 其余替换为 '_'.
 */
inline std::string sanitizeName(std::string_view Name) {
    std::string Result;
    Result.reserve(Name.size());
    for (char const Character : Name) {
        bool const IsSafe = (Character >= 'a' && Character <= 'z')
                         || (Character >= 'A' && Character <= 'Z')
                         || (Character >= '0' && Character <= '9')
                         || Character == '.' || Character == '_' || Character == '-';
        Result.push_back(IsSafe ? Character : '_');
    }
    return Result;
}

/**
 * @brief 临时目录路径(Unix domain socket 等命名资源驻留处).
 */
inline std::string tempDirectory() {
    char const* Value = std::getenv("TMPDIR");
    if (Value != nullptr && *Value != '\0') {
        return Value;
    }
    return "/tmp";
}

} // namespace pebble::infra::platform::impl
