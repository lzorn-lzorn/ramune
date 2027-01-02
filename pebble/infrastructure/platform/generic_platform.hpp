// generic_platform.hpp —— 平台高层门面(highlevel 全局单例).
//
// 定位: platform 两层结构中的 highlevel. 本门面只依赖 lowlevel 的 os
// 全局单例(os.hpp): 上层从这里进入, 不直接触碰 os 底层实现; 具体能力
// 由 reality/ 各模块提供(os.hpp 已聚合暴露, 本头文件经其触达).

#pragma once

#include <infrastructure/platform/os.hpp>

namespace pebble::infra {

/**
 * @brief 平台高层门面(全局单例, 仅依赖 platform::os 单例).
 */
class generic_platform {
public:
    /// 全局单例.
    static generic_platform& instance() noexcept {
        static generic_platform Singleton;
        return Singleton;
    }

    /// 底层 os 单例(本门面的唯一依赖).
    [[nodiscard]] platform::os& os() noexcept { return platform::os::self(); }

    /// 生成 uid(经 os 提供的能力创建, 上层不直接生成).
    [[nodiscard]] platform::uid makeUId() noexcept {
        return platform::os::self().makeUId();
    }
};

} // namespace pebble::infra
