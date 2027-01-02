// process_tree.cpp —— 进程树注册表与 process 元数据访问器(平台无关).
//
// 结构: 进程元数据保存在 process 对象自身(其平台状态的基类
// process_tree_node), 并经 foundation 侵入式红黑树挂在进程树上:
//   * 库启动(注册表首次访问)定格本进程 self 根节点;
//   * spawn 成功时 adoptChild 定格出生快照并链接为 self 的子节点;
//   * 此后元数据查询走树, 只有树外进程与利用率采样用系统 API.
// 本文件零平台分支, 系统能力全部经 native.hpp 桥接.

#include <infrastructure/platform/reality/process/process_tree.hpp>

#include <string_view>

#include <foundation/type.hpp>
#include <infrastructure/platform/reality/process/native.hpp>
#include <infrastructure/platform/reality/process/process.hpp>

namespace pebble::infra::platform::impl {

namespace {

/**
 * @brief 从路径取可执行文件名("a/b/c" → "c").
 */
std::string fileNameOf(std::string const& Path) noexcept {
    size_t const Separator = Path.find_last_of("\\/");
    return Separator == std::string::npos ? Path : Path.substr(Separator + 1);
}

} // namespace

process_tree::process_tree() noexcept {
    // 库启动: 定格本进程(self)根节点(一次系统查询; 失败时最少字段兜底)
    SelfNode.Pid = getSelfProcessId();
    SelfNode.IsRunning = true; // 库存活期间 self 恒在运行
    if (auto Info = queryNativeProcessInfo(SelfNode.Pid); Info) {
        SelfNode.StartTime = Info->StartTime;
        SelfNode.ThreadCount = Info->ThreadCount;
        SelfNode.Priority = Info->Priority;
        SelfNode.Name = std::move(Info->Name);
        SelfNode.ImagePath = std::move(Info->ImagePath);
        SelfNode.CommandLine = std::move(Info->CommandLine);
    } else {
        SelfNode.Name = "self";
    }
    Tree.insert(SelfNode);
}

process_tree& process_tree::self() noexcept {
    // 故意泄漏: 进程树与库同寿, 规避静态析构顺序问题
    static auto* const Registry = new process_tree();
    return *Registry;
}

process_tree_node* process_tree::root() noexcept {
    return &SelfNode;
}

process_tree_node* process_tree::find(process_id Pid) noexcept {
    auto const It = Tree.find(Pid);
    return It == Tree.end() ? nullptr : &*It;
}

process_tree_container& process_tree::nodes() noexcept {
    return Tree;
}

bool process_tree::attachChild(process_tree_node& Node) noexcept {
    auto const [It, Inserted] = Tree.insert(Node);
    (void)It;
    if (!Inserted) {
        return false; // pid 冲突(复用/残留), 不重复链接
    }
    Node.Parent = &SelfNode;
    ++SelfNode.ChildCount;
    return true;
}

void process_tree::detach(process_tree_node& Node) noexcept {
    // 先摘自身
    if (Node.Pid != InvalidProcessId) {
        Tree.erase(Node.Pid);
    }
    // 子节点重挂到 self 根, 保证树结构不悬空
    for (auto It = Tree.begin(); It != Tree.end(); ++It) {
        if (It->Parent == &Node) {
            It->Parent = &SelfNode;
            ++SelfNode.ChildCount;
        }
    }
    if (Node.Parent != nullptr) {
        --Node.Parent->ChildCount;
        Node.Parent = nullptr;
    }
}

// ---- spawn 后的公共收尾: 定格出生快照 + 挂树 --------------------------------

void adoptChild(process_tree_node& Node, spawn_spec const& Spec) noexcept {
    // 静态字段优先来自一次原生查询(可解析真实路径/完整命令行);
    // 失败(进程已亡等)时以创建规格兜底, 保证字段不空.
    if (auto Info = queryNativeProcessInfo(Node.Pid); Info) {
        Node.ParentPid = Info->ParentPid;
        Node.StartTime = Info->StartTime;
        Node.ThreadCount = Info->ThreadCount;
        Node.Priority = Info->Priority;
        Node.Name = std::move(Info->Name);
        Node.ImagePath = std::move(Info->ImagePath);
        Node.CommandLine = std::move(Info->CommandLine);
    } else {
        Node.ParentPid = getSelfProcessId();
        Node.Name = fileNameOf(Spec.Executable);
        Node.ImagePath = Spec.Executable;
        Node.CommandLine = Spec.Executable;
        for (std::string const& Argument : Spec.Arguments) {
            Node.CommandLine += ' ';
            Node.CommandLine += Argument;
        }
    }
    Node.IsRunning = true;
    Node.IsZombie = false;
    (void)process_tree::self().attachChild(Node);
}

} // namespace pebble::infra::platform::impl

