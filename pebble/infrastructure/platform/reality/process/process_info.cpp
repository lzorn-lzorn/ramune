// process_info.cpp —— 元数据查询公共实现(树优先, 平台无关).
//
// 查询路径:
//   * 树内进程(库启动时的 self 与 spawn 创建的子进程): 元数据直接来自
//     process 对象内保存的结构(进程树), 零系统调用;
//   * 树外进程(任意外部 pid): 退化到原生查询(queryNativeProcessInfo 等).
// 利用率采样(sampling)与此无关, 恒走系统 API.

#include <infrastructure/platform/reality/process/process_info.hpp>

#include <utility>

#include <infrastructure/platform/reality/process/native.hpp>
#include <infrastructure/platform/reality/process/process.hpp>
#include <infrastructure/platform/reality/process/process_tree.hpp>

namespace pebble::infra::platform {

namespace {

/**
 * @brief 树节点 → 元信息快照(纯结构拷贝, 零系统调用).
 */
process_info snapshotFromNode(impl::process_tree_node const& Node) noexcept {
    process_info Info;
    Info.Pid = Node.Pid;
    Info.ParentPid = Node.ParentPid;
    Info.ChildCount = Node.ChildCount;
    Info.ThreadCount = Node.ThreadCount;
    Info.Priority = Node.Priority;
    Info.IsRunning = Node.IsRunning;
    Info.IsZombie = Node.IsZombie;
    Info.StartTime = Node.StartTime;
    Info.Name = Node.Name;
    Info.ImagePath = Node.ImagePath;
    Info.CommandLine = Node.CommandLine;
    return Info;
}

} // namespace

std::expected<process_info, platform_error> queryProcessInfo(process_id Pid) {
    // 树内进程: 结构即元数据, 不碰系统 API
    if (impl::process_tree_node const* const Node = impl::process_tree::self().find(Pid)) {
        return snapshotFromNode(*Node);
    }
    // 树外进程: 原生查询
    return impl::queryNativeProcessInfo(Pid);
}

std::expected<foundation::dynamic_array<process_info>, platform_error>
enumerateProcesses() {
    // 先取全系统原生枚举, 再用树内进程覆盖(树是库内元数据的权威)
    auto Result = impl::enumerateNativeProcesses();
    if (!Result) {
        return std::unexpected(std::move(Result.error()));
    }

    impl::process_tree& Registry = impl::process_tree::self();
    foundation::dynamic_array<process_id> TreePids;
    TreePids.reserve(Registry.nodes().size());
    for (auto const& Node : Registry.nodes()) {
        TreePids.append(Node.Pid);
    }

    // 原生枚举中属于树内的条目: 以树内结构覆盖
    for (process_info& Info : *Result) {
        if (impl::process_tree_node const* const Node = Registry.find(Info.Pid)) {
            Info = snapshotFromNode(*Node);
        }
    }
    // 树内存在而原生枚举缺失的条目(如刚退出尚未回收): 补进列表
    for (process_id const Pid : TreePids) {
        bool Found = false;
        for (process_info const& Info : *Result) {
            if (Info.Pid == Pid) {
                Found = true;
                break;
            }
        }
        if (!Found) {
            if (impl::process_tree_node const* const Node = Registry.find(Pid)) {
                Result->append(snapshotFromNode(*Node));
            }
        }
    }
    return Result;
}

bool isProcessRunning(process_id Pid) noexcept {
    // 树内进程: 结构内缓存的生命状态; 树外: 原生探测
    if (impl::process_tree_node const* const Node = impl::process_tree::self().find(Pid)) {
        return Node->IsRunning;
    }
    return impl::isNativeProcessRunning(Pid);
}

std::expected<process_info, platform_error> process::query() const {
    return queryProcessInfo(pid());
}

} // namespace pebble::infra::platform
