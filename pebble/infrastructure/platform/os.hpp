// os.hpp —— 平台底层门面(os 全局单例).
//
// 定位: platform 两层结构中的 lowlevel —— 封装 os 底层模型.
//   * reality/os/ 目录下集中了全部平台实现(apple / linux / win32)与
//     内部共享头, 对应操作全部经本门面暴露;
//   * 上层(generic_platform / reality 模块)只需包含本头文件即可触达
//     平台全部能力, 实例级平台服务(如 uid 生成)经 os 全局单例访问.
//
// 聚合暴露的能力:
//   * reality/process —— 进程生命周期 / 进程元信息 / 利用率采样;
//   * reality/ipc —— 双向通道 / 命名唤醒 / 跨进程互斥 / 帧协议 /
//     共享内存映射 / 共享内存 SPSC 环;
//   * utilities/uid —— uid 统一经 os::self().makeUId() 创建.

#pragma once

#include <memory>

#include <infrastructure/platform/common.hpp>
#include <infrastructure/platform/reality/ipc/frame.hpp>
#include <infrastructure/platform/reality/ipc/ipc.hpp>
#include <infrastructure/platform/reality/ipc/ring.hpp>
#include <infrastructure/platform/reality/ipc/shared_file_mapping.hpp>
#include <infrastructure/platform/reality/process/process.hpp>
#include <infrastructure/platform/reality/process/process_info.hpp>
#include <infrastructure/platform/reality/process/sampling.hpp>
#include <infrastructure/platform/utilities/uid.hpp>

namespace pebble::infra::platform {

/**
 * @brief 平台底层单例(可移动不可复制).
 * @note 实例级能力(uid 生成)经 self() 访问; 其余能力经本头文件
 *       聚合暴露的 reality 模块接口直接调用.
 */
class os {
public:
    os() noexcept;
    ~os();
    os(os&&) noexcept;
    os& operator=(os&&) noexcept;
    os(os const&) = delete;
    os& operator=(os const&) = delete;

    /// 全局单例(进程内唯一).
    static os& self() noexcept {
        static os Instance;
        return Instance;
    }

    /// 生成 uid(平台原生能力; 原生失败时经内部回退保证非零).
    [[nodiscard]] uid makeUId() noexcept;

private:
    class real_os;
    std::unique_ptr<real_os> RealOSBackend;
};

} // namespace pebble::infra::platform
