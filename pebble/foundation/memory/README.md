# pebble/foundation/memory — 内存子系统

与旧 `infra/memory` 的定位一致(引擎 CPU 侧内存基础设施), 但为**全新实现, 不追求兼容**。
核心思想: 把"分配算法"、"内存出处"、"观测/保护"、"对象语义"做成互不纠缠的四根轴,
全部经 C++20 concept + 模板在编译期装配 —— **全模块无虚函数、零引擎依赖(仅标准库)**。

## 1. 架构总览

```
┌────────────────────────────────────────────────────────────────────────┐
│ facade   heap(基础内存分配器) · frame_heap(帧分配器)                   │
│          std_allocator<T,Alloc>(STL 适配) · new_delete(全局 new, opt-in) │
└──────────────┬─────────────────────────────────────────────────────────┘
               │ alloc_strategy(concept)
┌──────────────▼─────────────────────────────────────────────────────────┐
│ strategy  栈式 bump_strategy · 堆式 free_list_strategy                 │
│           中央堆 segregated_strategy(size class + span + 无锁页表)    │
│           线程局部堆 thread_cache<central_pool>(TLS lookaside)        │
│           组合器 routing(尺寸/对齐路由) · 直通 malloc_fallback         │
└──────────────┬─────────────────────────────────────────────────────────┘
               │ segment_source(concept): "给我一段可细分的内存"
┌──────────────▼─────────────────────────────────────────────────────────┐
│ source    os_source(OS 页) · malloc_source · static_arena_source(栈/静态) │
│           segment_list_source(多段不连续, 段内合并段间隔离)            │
└──────────────┬─────────────────────────────────────────────────────────┘
               │
┌──────────────▼─────────────────────────────────────────────────────────┐
│ 横切      monitor(计数器/事件环/实时区间注册表, 编译期可选)             │
│           protect(守卫头+canary+投毒 / UAF 隔离队列, 编译期可选)        │
│           gc(gc_header/type_descriptor/handle_table/gc_handle/root_registry) │
└─────────────────────────────────────────────────────────────────────────┘
```

**两条分配路径**: ①通用小对象 `heap → thread_cache(TLS) → segregated_strategy(中央) → free_list_strategy(span 池) → os_source`;
②帧内存 `frame_heap → bump_strategy(每线程双缓冲) → 来源`, 溢出兜底到 `heap`。

## 2. 目录划分(按轴, 不再 impl 一把梭)

| 目录 | 内容 |
|---|---|
| `core/` | 基础工具(自研 spinlock/对齐/盐)、编译开关、`segment`、`alloc_hints`、size-class 表(consteval)、全部 concept |
| `source/` | 内存来源: OS 页 / 系统堆 / 静态缓冲 / 多段不连续列表 |
| `strategy/` | 分配算法: 栈式 bump、堆式自由链、中央 size-class 池、线程局部堆、路由 |
| `frame/` | `frame_allocator`(每线程双缓冲 bump + 溢出链 + 嵌套 mark) |
| `monitor/` | `monitor.hpp`(计数器 + 无锁事件环 + 分片实时注册表, 装饰策略) |
| `protect/` | `guard.hpp`(守卫头/canary/投毒)、`quarantine.hpp`(UAF 延迟释放) |
| `gc/` | `gc_header`+`gcNew/gcDelete`、`type_descriptor`、`handle_table`、`gc_handle<T>`、`root_registry` |
| `facade/` | `heap`(默认装配门面)、`frame_heap`、`std_allocator`、全局 new 覆盖 |

## 3. 与旧 memory 的关键差异(为性能/简洁)

| 维度 | 旧 infra/memory | 新 pebble/foundation/memory |
|---|---|---|
| 多态 | 具体类 + 少量模板 | **全 concept + 模板, 零虚函数**, 热路径编译期扁平化 |
| 策略×来源 | 内置耦合(PageAllocator 固定 OS 页) | **解耦**: 任意策略 × 任意来源, 组合器拼装 |
| span 元数据 | 独立对象池 + MetadataBudget 预算 | **span 头内嵌 span 首部**(无独立池/无预算账本); span 内存复用 free_list_strategy(空闲 span 自动合并、整段归还) |
| 页表 | 2^18 L1 静态 + 2MB L2 chunk | 2^18 L1 静态(2MB) + 2^18 条目 L2 chunk(4MB/个, 按 1GB 窗口惰性分配), 查找仍 2 次 acquire load |
| 大对象 | dedicated region 缓存 + 节点池 | 中对象走堆式自由链, 大/超对齐直通系统(24B 头, 魔数校验防双重释放) |
| 元数据隔离 | MetadataBudget 双模式 | 内部元数据统一 `allocateMetadata`(直接 malloc), 全局 new 替换后天然无递归 |
| 监控 | 事件总线 + 观察器(运行期绑定) | 编译期开关的装饰策略: 计数器 + 无锁事件环 + **分片实时注册表**(指针→{尺寸/调用者/帧/标签}, 计数以登记尺寸为准; 容量耗尽丢弃并计数, 不静默), 关闭零开销 |
| GC 助力 | EncodedPtr(仅防误用) | **handle_table + gc_handle**(支持搬移 GC 重定位)、type_descriptor、root_registry、标记位/代际头 |
| 栈式策略 | ScratchAllocator 旁路 | bump_strategy 一等策略, 可 over 任意来源(含栈/静态缓冲) |

## 4. 编译开关(CMake, 默认全关 = 零开销)

| 选项 | 默认 | 作用 |
|---|---|---|
| `NEWMEM_ENABLE_MONITORING` | OFF | 计数器/事件环/实时注册表 + 调用者捕获 |
| `NEWMEM_ENABLE_GUARDS` | OFF | 守卫头 + 随机 canary + 前后守卫 + 释放投毒 |
| `NEWMEM_ENABLE_FREELIST_PROTECTION` | OFF | 空闲链 next 指针按(盐^块地址)混淆 |
| `NEWMEM_ENABLE_UAF_QUARANTINE` | OFF | 释放先入无锁环延迟复用(UAF 窗口) |
| `NEWMEM_ENABLE_GLOBAL_NEW` | OFF | 编译全局 operator new/delete 覆盖 TU |
| `NEWMEM_DEBUG_INSTRUMENT` | ON | Debug 配置自动开启 guards+quarantine |

全部经 INTERFACE `PUBLIC` 定义传播, 头文件与消费方 ODR 一致。

## 5. 用法示例

```cpp
#include <foundation/memory/facade/heap.hpp>
#include <foundation/memory/facade/frame_heap.hpp>
#include <foundation/memory/facade/std_allocator.hpp>
#include <foundation/memory/gc/gc_header.hpp>
#include <foundation/memory/gc/gc_handle.hpp>
#include <foundation/memory/gc/root_registry.hpp>

using namespace pebble::foundation::memory;

heap& EngineHeap = heap::instance();
void* Ptr = EngineHeap.allocate(1024, 16, alloc_hints{.Tag = 7});   // 失败抛 bad_alloc
void* Ptr2 = EngineHeap.tryAllocate(1 << 20);                        // 失败返回 nullptr
EngineHeap.deallocate(Ptr, 1024);
void* Ptr3 = EngineHeap.reallocate(Ptr2, 1 << 20, 2 << 20);

// 帧内存(每线程双缓冲)
frame_heap::bind(&EngineHeap, 4 * 1024 * 1024);
frame_heap::beginFrame(FrameId);
void* Scratch = frame_heap::allocate(64 * 1024);
auto Mark = frame_heap::mark();              // 嵌套回卷(mark 类型为嵌套类型, 用 auto)
frame_heap::release(Mark);
frame_heap::reset();                       // fence 完成后回收非活跃缓冲

// 自定义装配: 栈式 bump over 栈上缓冲, 零 syscall
bump_strategy<static_arena<256 * 1024>> Bump;

// GC 基础组件
struct node { node* Next; i32 V; };
NEWMEM_GC_TYPE_PTRS(node, offsetof(node, Next));
node* Node = gcNew<node>(EngineHeap, nullptr, 1);
root_guard<node*> Root(Node);
handle_table Table;
gc_handle<node> Handle = gc_handle<node>::make(&Table, Node, typeIdOf<node>());
Table.setPtr(Handle.index(), MovedPtr);        // 搬移 GC: 句柄自动指向新址
gcDelete(EngineHeap, Node);

// STL 容器走引擎堆(带状态: 可指名用哪个堆)
std::vector<i32, default_allocator<i32>> Vec;
```

## 6. 多线程模型(与旧 memory 同思路)

- **线程局部堆**: `thread_cache<Central>` TLS lookaside, 命中零共享; 批量 fetch/return 摊薄中央锁。
- **中央堆**: `segregated_strategy` 每 class × 8 分片自旋锁, 分片间 steal; span 生命周期由页表 + Released 标志保护(注册先于分发、全部回收后才反注册)。
- **释放不信任调用方尺寸**: 统一经无锁两级页表反查真实 class(2 次 acquire load)。
- **堆式自由链**: 单自旋锁(中/大对象, 热路径由上层吸收), 地址序合并, 段间绝不合并。
  契约: Align 为 2 的幂(8 ≤ Align ≤ 16MB); 块内偏移字使释放/反查无需调用方尺寸/对齐。
- 契约: 通用堆为"多线程 + TLS 快路径 + 分片慢路径", 不承诺有界延迟; 音频/渲染提交等路径请用预留容量或帧分配器。

## 7. 测试

冒烟/压力测试已并入引擎统一测试树: [`tests/foundation/memory_smoke.cpp`](../../tests/foundation/memory_smoke.cpp)
(Catch2), 覆盖小/中/大对象、多线程竞争、realloc/usableSize、帧双缓冲与嵌套 mark、
栈式/堆式策略、多段不连续来源、静态缓冲来源、GC 组件、监控快照。

同一源码注册两个 ctest 目标(见 `tests/foundation/CMakeLists.txt`), 覆盖编译开关两端:

| ctest 目标 | NEWMEM_* 开关 |
|---|---|
| `test_memory_smoke` | 监控 + 守卫 + 空闲链保护 + UAF 隔离 全部 ON |
| `test_memory_smoke_baseline` | 全部 OFF —— 零开销基线 |

运行:

```
cmake --build cmake-build-debug --target test_memory_smoke test_memory_smoke_baseline
ctest --test-dir cmake-build-debug -R "test_memory_smoke" --output-on-failure
```

> 编译开关是 per-TU 的: 模块为 header-only, 测试目标经 `target_compile_definitions`
> 直接覆盖头内默认值(全关), 与引擎其余部分无 ODR 冲突。

## 8. 实现要点与坑(供后续维护)

- **无虚函数/零引擎依赖**: 全部组件经 concept + 模板装配, 热路径编译期扁平化;
  内部元数据一律 `allocateMetadata`(直接 malloc), 全局 new 替换后无自递归。
- **span 头内嵌 span 内存 + 释放复用** → 必须用"页表条目代次(Gen)"防 ABA:
  页表条目携带 {Span, Class, Shard, Gen}, 归还路径先按稳定条目锁分片, 锁内
  复核代次/释放位, 否则同址复用会把旧指针还进新 span。
- **堆式自由链**: 拆分路径把块头 Size 更新为实际占用(否则释放首个块会误判
  "整段空闲"提前归还整段); **整块取用路径保持 Size 原值**(碎尾并入占用区,
  释放时整段空闲判定才能成立)。释放 = 插回地址序链 → 前后合并(仅同段) → 整段归还。
- **门面静态函数与基类成员同名会隐藏** → `instance().flushDeferredFrees()`
  会静默递归调用静态自身, 必须 `instance().base::flushDeferredFrees()` 显式限定。
- **守卫头固定于用户指针前 48B**(pad 在块首吸收超对齐), 否则 align>16 的
  分配在释放时读到错误偏移。
