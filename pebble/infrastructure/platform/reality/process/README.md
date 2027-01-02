# Process 模型

`platform` 分两层:lowlevel 是 **os 底层门面**(`platform/os.hpp` 的全局单例
`os`,实现全部收在 `platform/os/{apple,linux,win32}` 平台目录内),highlevel
是 **generic_platform**(`platform/generic_platform.hpp`,只依赖 os 单例)。
上层能力模块统一放在 `platform/reality/` —— 本模块 `reality/process` 承载
**进程域**全部封装:生命周期(创建/等待/终止/进程树)、元信息(描述性信息)
与利用率采样(CPU/内存/网络)。

## 一、封装结构

```
platform/
├── generic_platform.hpp   highlevel 门面: 全局单例, 仅依赖 os 单例
├── os.hpp                 lowlevel 门面: os 全局单例 + 聚合暴露全部底层能力
├── reality/               上层模块(平台无关接口; 平台实现集中在 os/ 下)
│   ├── os/                ★ 全部平台实现唯一收容处
│   │   ├── posix_support.hpp              内部共享头(仅后端包含)
│   │   └── {apple,linux,win32}/           当前平台目录, 各含:
│   │        process.cpp(生命周期) pipe.cpp(管道) process_info.cpp(元信息
│   │        原生查询) sampling.cpp(计数器) ipc.cpp(通道/唤醒/互斥)
│   │        shared_file_mapping.cpp(共享内存) os_backend.cpp(uid)
│   ├── process/           进程域模块(元数据 + 生命周期 + 采样)
│   │     process.hpp(process 对象/pipe/spawn_spec) process_info.hpp(快照)
│   │     sampling.hpp/sampling.cpp(利用率采样) native.hpp(平台桥)
│   │     process_tree.hpp/process_tree.cpp(★ 进程树: 元数据权威存储)
│   │     process_info.cpp(树优先查询) process_access.hpp(析构公共实现)
│   └── ipc/               通信模块(纯平台无关: 接口)
│         frame.hpp / ipc.hpp / ring.hpp / shared_file_mapping.hpp
└── utilities/             uid 等(生成统一经 os::self().makeUId())
```

### 封装要点

- **pimpl 平台状态**:`process` 只暴露移动语义,内部 `platform_related_process`
  持有原生句柄(Windows `HANDLE`,POSIX `pid_t`),析构关句柄但**不自动 kill
  也不自动 wait**。
- **错误模型**:所有可能失败的 API 返回 `std::expected<..., platform_error>`
  (`platform_error{Code, What}` = 平台原生错误码 + UTF-8 可读描述),绝不抛异常;
  高频平台错误不适合异常(见 `docs/devnote.md` 错误码约定)。
- **退出结果缓存**:POSIX 上 `waitpid` 回收后结果缓存在 `LastExit`,重复
  `wait/tryWait/isRunning` 幂等;`wait` 用 `WNOHANG` 轮询而非阻塞(可移植,
  不依赖 pidfd),超时返回 `Code=ETIMEDOUT`。
- **管道所有权**:`spawn` 成功后,传入管道的子进程端由 spawn 在父进程侧
  关闭(StandardInput 读端、StandardOutput/StandardError 写端),调用方持有
  互补端 —— 对端因此能观察到 EOF,这是 watchdog 存活判定的基础。
- **进程树即元数据权威**:`process` 对象自身保存元信息(其平台状态的基类
  `process_tree_node` 即 foundation 侵入式红黑树节点, 键 = pid);库启动时
  定格 self 根节点, `spawn` 成功时 `adoptChild` 定格出生快照并链接为 self
  的子节点。此后 `queryProcessInfo / enumerateProcesses / isProcessRunning`
  以及 `process` 的元数据访问器全部走这棵树,**零系统调用**;只有树外的
  外部进程与利用率采样才使用系统 API。节点随 process 堆状态分配, 地址
  稳定, process 移动不影响树链接。
- **环形队列不重复造轮子**:进程内 `foundation::spsc_ring<T, Capacity>`
  (foundation/concurrent/spsc_ring.hpp)是 `foundation::concurrent_buffer`
  的编译期容量包装(存储经 foundation 内存门面分配, 零平台依赖);跨进程
  `shared_spsc_ring<T>`(reality/ipc/ring.hpp)用 `shared_block_allocator`
  (自相对指针)把 concurrent_buffer 的槽位引导进共享块, 同一套无锁 SPSC
  算法复用两种形态。
- **依赖方向**:本模块只经 `os.hpp` 触达平台能力(include 聚合),不直接
  include reality/os/ 平台目录内部头(唯一例外是后端 .cpp 使用的内部共享头
  `reality/os/posix_support.hpp` 等)。**平台实现全部集中在
  `reality/os/{apple,linux,win32}/` 单一目录**, 改一处平台行为只动一个
  目录; reality 各子模块只含平台无关接口, 不含任何平台目录。

## 二、平台细节

| 能力 | Linux | macOS | Windows |
|---|---|---|---|
| 创建 | `posix_spawnp` + `dup2` 重定向 + `addchdir_np`(glibc≥2.29)+ 信号掩码复位/SIGPIPE 复位 + CLOEXEC(未重定向标准流显式钉住) | 同左(`addchdir_np` 10.15+) | `CreateProcessW` + `STARTUPINFOEXW` 属性列表句柄白名单(精确继承)+ `CREATE_UNICODE_ENVIRONMENT` |
| 等待 | `waitpid(WNOHANG)` 轮询,退出缓存 | 同左 | `WaitForSingleObject`(原生超时) |
| 优雅终止 | SIGTERM → 3 秒窗口 → SIGKILL | 同左 | 进程组广播 CTRL_BREAK → 3 秒窗口 → `TerminateProcess` |
| 进程树 | `NewProcessGroup` 时整组信号;否则扫 /proc 建父子表深先强杀 | 进程组信号;否则 KERN_PROC_ALL 建树 | Toolhelp32 快照建树,深先 `TerminateProcess` |
| 父进程死亡信号 | `prctl(PR_SET_PDEATHSIG)` ✅ | ❌(心跳 + stdin EOF 兜底) | ❌(同左) |
| 元信息来源 | `/proc/<pid>/{stat,cmdline,exe,children}` | `proc_pidinfo` / `proc_pidpath` / KERN_PROCARGS2 | Toolhelp32 + `QueryFullProcessImageNameW` + PEB 命令行(读目标进程内存) |
| 进程 CPU | stat utime+stime(clock tick→ns) | PROC_PIDTASKINFO(直接纳秒) | `GetProcessTimes`(100ns 刻度) |
| 每进程网络字节 | `/proc/<pid>/net/dev`(需 root,常不可用) | 无公开接口 → -1 | 无公开接口 → -1 |

身份校验注意:`process_info.StartTime` 是平台刻度(Windows 100ns@1601 /
Linux tick / macOS Unix 秒),仅同平台可比;跨平台判断"pid 是否复用"用同平台
两次查询的 StartTime 比对。

## 三、元数据:进程对象内嵌 + 侵入式红黑树进程树

进程信息拆成互不耦合的两部分:

1. **元数据(process 内嵌)** —— 描述性信息**保存在 process 对象自身**
   (Name/ImagePath/CommandLine/StartTime/ParentPid/ThreadCount/Priority
   为出生快照, IsRunning 由生命周期操作就地维护)。每个 process 的平台
   状态公开派生自 `impl::process_tree_node`(foundation 侵入式红黑树节点,
   键 = pid),挂在一棵库级进程树上:库启动时定格 self 根节点,spawn 时把
   子进程节点链接为 self 的子节点。查询(`queryProcessInfo` /
   `enumerateProcesses` / `isProcessRunning` / `process` 的
   `name()`/`parentPid()`/`childCount()` 等访问器)**基于树结构, 零系统
   调用**;树外的外部进程退化到原生查询。
2. **利用率采样(sampling.hpp)** —— 消耗性:CPU/内存/网络占用。**恒走
   系统 API**(`queryProcessUtilization` / `querySystemUtilization` 与
   `process_sampler` / `system_sampler`)。

**双采样原理**:CPU 占用率是"两次采样之间的增量比值"——`ΔCPU时间 / Δ墙钟
时间`(网络速率同理)。首次采样没有增量,`CpuPercent`/速率为 0。口径差异:
单进程 `CpuPercent` 是**核数口径**(多线程满载可 >100,4 核满载 ≈ 400),
整机 `system_utilization.CpuPercent` 是 **0..100 整机口径**。平台层只读
"原生计数器"(native.hpp),增量换算集中在平台无关的 `sampling.cpp`,
零平台分支。

支持矩阵:`SocketCount`(打开的网络套接字数)三平台尽力而为,无权限为 0;
每进程网络字节只有 Linux 在 root 下可用,其余置 -1;`GpuPercent` 恒为 -1
(不支持的哨兵,预留扩展)。

## 四、使用方式

```cpp
#include <infrastructure/platform/os.hpp>  // lowlevel 门面: 聚合全部能力
// 或只取本模块: <infrastructure/platform/reality/process/process.hpp>
//              <infrastructure/platform/reality/process/sampling.hpp>

namespace platform = pebble::infra::platform;

// 1. 创建: 带标准输出管道, 参数不含 argv[0]
auto Stdout = platform::pipe::make();
platform::spawn_spec Spec;
Spec.Executable = "/bin/sleep";
Spec.Arguments = {"5"};
Spec.StandardOutput = &*Stdout;   // spawn 成功后子进程端已由 spawn 关闭
auto Child = platform::process::spawn(Spec);

// 2. 等待(带超时)与退出码
if (auto Exit = Child->wait(10'000); Exit) {
    // Exit->State == EProcessState::Exited, Exit->Code == 0
}

// 3. 优雅终止 / 强杀 / 进程树
Child->terminate(false);   // SIGTERM/CTRL_BREAK → 3s → 强杀
Child->killTree();         // 需要 Spec.NewProcessGroup = true 或快照建树

// 4. 元数据: 内嵌在 process 对象, 经进程树查询(零系统调用)
REQUIRE(Child->parentPid() == platform::getSelfProcessId());
REQUIRE(!Child->name().empty());
REQUIRE(Child->childCount() == 0);
if (auto Info = platform::queryProcessInfo(Child->pid()); Info) {
    // Info->ParentPid / Info->ChildCount / Info->ThreadCount / Info->Priority
}
for (auto const& Item : *platform::enumerateProcesses()) { /* ... */ }

// 5. 利用率采样: 周期轮询用 sampler, 手动控制用 Prev 指针
platform::process_sampler ProcProbe;
for (;;) {
    if (auto U = ProcProbe.sample(Child->pid()); U) {
        // U->CpuPercent(核数口径) / U->ResidentBytes / U->SocketCount
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
}

platform::system_sampler SysProbe;
if (auto S = SysProbe.sample(); S) {
    // S->CpuPercent(整机) / S->MemoryPercent / S->NetSendRateBps
}

// 6. uid: 上层统一经 os 单例创建(不直接生成)
pebble::infra::uid const Id = platform::os::self().makeUId();
// 或经高层门面: pebble::infra::generic_platform::instance().makeUId()
```

语义约定速查:

- `wait/tryWait` 仅对**本对象创建**的子进程有效(POSIX 语义);任意进程的
  存活探测用 `platform::isProcessRunning`;
- 析构不自动回收:不 wait 的子进程在 POSIX 上滞留为僵尸,需要回收语义时
  显式 `wait/tryWait`,或按 `Detached` 创建;
- `terminate(false)` 是"先礼后兵"而非纯软信号:3 秒未退自动强杀;
- `killTree` 返回只保证信号已发出,孙代是否死透用 `isProcessRunning` 复核。
