// common.hpp —— 平台层公共类型: 错误与单次读写结果.
//
// 定位: platform 两层结构(lowlevel os 门面 / highlevel reality 模块)
// 共用的最小公共类型. reality 各模块与 os.hpp 均直接包含本文件,
// 不依赖任何具体模块的其余内容.
// 按 devnote 规范, 平台层所有可能失败的 API 返回
// std::expected<..., platform_error>, 绝不抛异常(平台错误属高频路径).

#pragma once

#include <string>

#include <foundation/type.hpp>

namespace pebble::infra::platform {

/// wait 的 TimeoutMilliseconds 传 0 表示无限等待.
inline constexpr u64 InfiniteTimeoutMilliseconds = 0;

/**
 * @brief 平台错误.
 * @note Code 为平台原生错误码(Windows: GetLastError; POSIX: errno),
 *       What 为 UTF-8 人类可读描述(含前缀语境).
 */
struct platform_error {
    i32 Code{0};
    std::string What;
};

/**
 * @brief 单次流式读写的结果.
 */
struct io_result {
    usize Transferred{0};  ///< 本次实际传输字节数
    bool WouldBlock{false}; ///< 非阻塞流当前无数据(仅读方向出现)
    bool IsEof{false};     ///< 对端已全部关闭(读: 写端全关; 写: 读端全关)
};

} // namespace pebble::infra::platform
