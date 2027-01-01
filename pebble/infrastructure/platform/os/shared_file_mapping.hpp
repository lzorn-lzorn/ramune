// shared_file_mapping.hpp — 文件映射原语: 双进程共享同一磁盘文件的映射视图.
//
// 定位: watchdog 等跨进程组件的 IPC 文件本体(真实文件 + 内存映射, 两侧打开
// 同一路径即共享同一物理页). 本模块属 PlatformOs 叶子目标 —— 不链接
// Infra / SDL / 字体, watchdog 独立进程与引擎共用同一实现(文件相关的跨平台
// 操作统一在此封装, 上层一律复用, 不私造平台分支).
//
// 命名(devnote): 创建/打开语义 create- / open- 前缀; 值通道 std::optional +
// PlatformError 错误文本; 成功与否绝不抛异常.
//
// 语义约定:
//   * createSharedFileMapping: 文件不存在则创建并扩展至 Size, 已存在则按需
//     扩至 Size(OPEN_ALWAYS 语义) —— 映射视图恒为 Size 字节;
//   * openSharedFileMapping: 文件必须已存在且不小于 MinSize, 否则失败
//     (防止旧版本残留文件被误映射);
//   * 两侧对映射内存的读写即时可见(同一物理页), 但映射文件落盘时机由 OS
//     决定 —— 崩溃留存靠 watchdog 的崩溃快照与共享日志文件, 不依赖映射文件;
//   * std::atomic 驻留映射内存的前提: 同主机双进程、同工具链、无锁原子.

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <utility>
#include <memory>
#include <string>

#include <foundation/common.hpp>
#include <foundation/containers/dynamic_array.hpp>

namespace pebble::infra::platform {

/**
 * @brief 文件映射句柄(值语义, 可移动不可复制).
 */
struct shared_file_mapping {
    void*    Base{nullptr};   ///< 映射基址(nullptr = 无效)
    usize   Size{0};         ///< 映射字节数
    u64 Handle0{0};      ///< 平台私有: Win32 映射句柄 / POSIX 文件描述符
    u64 Handle1{0};      ///< 平台私有: Win32 文件句柄 / POSIX 未用

    shared_file_mapping() = default;

    shared_file_mapping(void* InBase, usize InSize, u64 InHandle0, u64 InHandle1) noexcept
        : Base(InBase), Size(InSize), Handle0(InHandle0), Handle1(InHandle1) {}

    shared_file_mapping(shared_file_mapping const&) = delete;
    shared_file_mapping& operator=(shared_file_mapping const&) = delete;

    shared_file_mapping(shared_file_mapping&& Other) noexcept {
        *this = std::move(Other);
    }

    shared_file_mapping& operator=(shared_file_mapping&& Other) noexcept {
        if (this != &Other) {
            Base = Other.Base;
            Size = Other.Size;
            Handle0 = Other.Handle0;
            Handle1 = Other.Handle1;
            Other.Base = nullptr;
            Other.Size = 0;
            Other.Handle0 = 0;
            Other.Handle1 = 0;
        }
        return *this;
    }

    [[nodiscard]] bool valid() const noexcept { return Base != nullptr; }
};

/**
 * @brief 创建(或复用)并映射 IPC 文件.
 * @param Path 文件路径(UTF-8)
 * @param Size 映射字节数(文件被扩展至此大小)
 */
[[nodiscard]] std::expected<shared_file_mapping, std::string> createSharedFileMapping(std::string const& Path, usize Size);

/**
 * @brief 打开已存在的 IPC 文件并映射.
 * @param Path 文件路径(UTF-8)
 * @param MinSize 最小可接受尺寸(小于则判定为旧版本残留而失败)
 */
[[nodiscard]] std::expected<shared_file_mapping, std::string> openSharedFileMapping(std::string const& Path, usize MinSize);

/**
 * @brief 解除映射并关闭句柄(幂等, 可对已关闭句柄重复调用).
 */
void closeSharedFileMapping(shared_file_mapping& Mapping) noexcept;

} // namespace infra
