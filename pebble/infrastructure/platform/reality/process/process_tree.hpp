// process_tree.hpp —— 进程树(内部头文件, 不对外).
//
// 定位: 进程元数据的唯一权威存储. process 对象自身保存元信息(本结构
// 即其平台状态的基类), 并经 foundation 的侵入式红黑树节点挂在进程树上:
//   * 库首次使用时定格本进程(self)根节点(一次系统查询);
//   * spawn 成功时把新进程的节点链接为 self 的子节点(出生快照同样只在
//     创建时定格一次);
//   * 此后元数据查询(queryProcessInfo / enumerateProcesses /
//     isProcessRunning)优先走这棵树, 不碰系统 API; 只有树外的外部进程
//     与利用率采样才使用系统 API.
// 仅被 reality/process 模块内部包含.

#pragma once

#include <string>

#include <foundation/containers/intrusive/intrusive_rbtree.hpp>
#include <foundation/type.hpp>
#include <infrastructure/platform/reality/process/process_info.hpp>

namespace pebble::infra::platform {

struct spawn_spec;

namespace impl {

/**
 * @brief 进程树节点: 进程元信息 + 侵入式红黑树钩子(键 = pid).
 *
 * 生命周期约定:
 *   * 节点即 process 平台状态(platform_related_process)的基类, 随
 *     process 对象的堆状态分配 —— 地址稳定, process 移动不影响树链接;
 *   * 根节点(self)由注册表直接持有, 库级存活;
 *   * IsRunning/IsZombie 是"结构内缓存语义": 由生命周期操作
 *     (spawn/tryWait/wait/isRunning 回收)就地维护, 不向系统重新查询.
 */
struct process_tree_node : foundation::rb_node_base {
    // ---- 元信息(出生时定格; 语义同 process_info, 见其注释) ----
    process_id Pid{InvalidProcessId};
    process_id ParentPid{InvalidProcessId};
    bool IsRunning{false};
    bool IsZombie{false};
    u64 StartTime{0};
    u32 ThreadCount{0};
    i32 Priority{0};
    u64 ChildCount{0};          ///< 树内直接子节点数
    std::string Name;           ///< 可执行文件名
    std::string ImagePath;      ///< 完整路径
    std::string CommandLine;    ///< 完整命令行

    // ---- 进程树结构 ----
    process_tree_node* Parent{nullptr}; ///< 树中的父节点(根为 nullptr)
};

/// 从节点提取键(pid)供红黑树使用.
struct process_tree_key_of {
    [[nodiscard]] process_id operator()(process_tree_node const& Node) const noexcept {
        return Node.Pid;
    }
};

using process_tree_container = foundation::intrusive_rbtree<
    process_tree_node, foundation::impl::transparent_less, process_tree_key_of, true>;

/**
 * @brief 进程树注册表(库级单例, 故意不析构, 规避静态析构顺序问题).
 */
class process_tree {
public:
    process_tree() noexcept;

    /// 库级单例(首次访问时定格 self 根节点).
    static process_tree& self() noexcept;

    /// 本进程(self)根节点.
    [[nodiscard]] process_tree_node* root() noexcept;

    /// 按 pid 查找(树内进程); 不在树内返回 nullptr.
    [[nodiscard]] process_tree_node* find(process_id Pid) noexcept;

    /// 树内容器(枚举时中序迭代, 节点即元信息).
    [[nodiscard]] process_tree_container& nodes() noexcept;

    /**
     * @brief 把新进程节点链接为 self 的子节点(spawn 成功后调用一次).
     * @return 是否链接成功(pid 冲突时不重复链接, 返回 false).
     */
    bool attachChild(process_tree_node& Node) noexcept;

    /**
     * @brief 摘除节点(process 析构时调用); 其子节点重挂到 self 根下.
     */
    void detach(process_tree_node& Node) noexcept;

private:
    process_tree_node SelfNode;     ///< 根节点: 本进程元数据
    process_tree_container Tree;    ///< 全部库创建进程(含 self), 键 = pid
};

/**
 * @brief spawn 成功后的公共收尾(各平台后端调用一次): 定格出生快照
 *        (一次原生查询, 失败以创建规格兜底)并链接为 self 的子节点.
 * @param Node 已填好 Pid 的进程节点(即 process 平台状态)
 * @param Spec 创建规格(原生查询失败时的兜底来源)
 */
void adoptChild(process_tree_node& Node, spawn_spec const& Spec) noexcept;

} // namespace impl

} // namespace pebble::infra::platform
