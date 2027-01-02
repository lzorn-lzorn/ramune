// shared_file_mapping.hpp —— 文件映射原语: 双进程共享同一磁盘文件的映射视图.
//
// 定位: 跨进程共享内存的本体(真实文件 + 内存映射, 两侧打开同一路径即共享
// 同一物理页), 也是 interprocess_mutex 等派生命名对象的宿主. 本模块属
// 平台层叶子 —— watchdog 独立进程与引擎共用同一实现.
//
// 语义约定:
//   * createSharedFileMapping: 文件不存在则创建并扩展至 Size, 已存在时
//     仅当实际尺寸小于 Size 才扩展(绝不收缩 —— 其他进程可能已映射更大的
//     视图, 收缩会导致其访问越界页崩溃); 映射视图恒为 Size 字节;
//   * openSharedFileMapping: 文件必须已存在且不小于 MinSize, 否则失败
//     (防止旧版本残留文件被误映射);
//   * 两侧对映射内存的读写即时可见(同一物理页), 但落盘时机由 OS 决定
//     —— 崩溃留存依赖上层快照与日志, 不依赖映射文件;
//   * std::atomic 驻留映射内存的前提: 同主机双进程、同工具链、无锁原子.

#pragma once

#include <expected>
#include <limits>
#include <string>
#include <utility>

#include <foundation/type.hpp>
#include <infrastructure/platform/os/common.hpp>

namespace pebble::infra::platform {

/**
 * @brief 文件映射句柄(可移动不可复制).
 */
struct shared_file_mapping {
    /// 平台无效句柄哨兵(不取 0: POSIX 文件描述符可为 0).
    static constexpr u64 InvalidHandle = std::numeric_limits<u64>::max();

    void* Base{nullptr};              ///< 映射基址(nullptr = 无效)
    usize Size{0};                    ///< 映射字节数
    u64 Handle0{InvalidHandle};       ///< Win32: 映射句柄 / POSIX: 文件描述符
    u64 Handle1{InvalidHandle};       ///< Win32: 文件句柄 / POSIX: 未用
    std::string Name;                 ///< 创建/打开时的路径(供派生命名对象使用)

    shared_file_mapping() = default;

    shared_file_mapping(void* InBase, usize InSize, u64 InHandle0, u64 InHandle1,
                        std::string InName)
        : Base(InBase), Size(InSize), Handle0(InHandle0), Handle1(InHandle1),
          Name(std::move(InName)) {
    }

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
            Name = std::move(Other.Name);
            Other.Base = nullptr;
            Other.Size = 0;
            Other.Handle0 = InvalidHandle;
            Other.Handle1 = InvalidHandle;
            Other.Name.clear();
        }
        return *this;
    }

    [[nodiscard]] bool isOpen() const noexcept { return Base != nullptr; }
};

/**
 * @brief 创建(或复用)并映射 IPC 文件.
 * @param Path 文件路径(UTF-8)
 * @param Size 映射字节数(文件不足时扩展至此大小, 已存在更大文件时不收缩)
 * @return 有效映射; 失败返回 platform_error
 */
std::expected<shared_file_mapping, platform_error> createSharedFileMapping(
    std::string const& Path, usize Size);

/**
 * @brief 打开已存在的 IPC 文件并映射.
 * @param Path 文件路径(UTF-8)
 * @param MinSize 最小可接受尺寸(小于则判定为旧版本残留而失败)
 * @return 有效映射; 失败返回 platform_error
 */
std::expected<shared_file_mapping, platform_error> openSharedFileMapping(
    std::string const& Path, usize MinSize);

/**
 * @brief 解除映射并关闭句柄(幂等, 可对已关闭句柄重复调用).
 */
void closeSharedFileMapping(shared_file_mapping& Mapping) noexcept;

} // namespace pebble::infra::platform
