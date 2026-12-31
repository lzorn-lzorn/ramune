#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <thread>
#include <type_traits>
#include <utility>

#include <foundation/common.hpp>

namespace pebble::foundation{
// ============================================================================
// infra/mpmc.hpp — 无锁 MPMC 队列集合（C++23）
// ============================================================================
// 包含:
//   - bounded_mpmc_queue<T, Capacity>  : Vyukov 有界环形队列（低延迟，O(1) 空/满）
//   - unbounded_mpmc_queue<T>          : moodycamel 风格分段无界队列（高并发扩展）
//   - concurrent_queue<T, Policy>     : 统一适配入口
//       Policy = Vyukov<Capacity> | Moody
//   - Concepts: core_queue / backpressure_queue
//   - 泛型算法: drain / pumpOneElement / pump
// ============================================================================


// ============================================================================
// 1. bounded_mpmc_queue<T, Capacity> — Vyukov 有界环形队列
// ============================================================================
// 语义保证:
//   - 编译期固定容量 (2 的幂, >= 2)
//   - tryPush 失败 = 队满 (硬背压, 原值完好)
//   - O(1) 空/满检查, 路径极短
//   - 元素类型要求: nothrow move constructible (Cell->Data.emplace)
// ============================================================================
template <typename T, usize Capacity = 1024>
// TODO: 提升至编译期函数
    requires (Capacity >= 2 && (Capacity & (Capacity - 1)) == 0)
class bounded_mpmc_queue {
    static_assert(
                  std::is_nothrow_move_constructible_v<T>,
                  "bounded_mpmc_queue: T must be nothrow move constructible "
                  "(CAS 认领槽位后必须完成发布, 抛出会使队列卡死)"
                 );

    struct cell {
        std::atomic<usize> Sequence;
        std::optional<T>   Data;
    };

    static constexpr usize Mask = Capacity - 1;

    alignas(CacheLineSize) cell               Buffer[Capacity];
    alignas(CacheLineSize) std::atomic<usize> EnqueuePos {0};
    alignas(CacheLineSize) std::atomic<usize> DequeuePos {0};

public:
    using value_type = T;

    bounded_mpmc_queue() noexcept {
        for (usize I = 0; I < Capacity; ++I) {
            Buffer[I].Sequence.store(I, std::memory_order_relaxed);
        }
    }

    bounded_mpmc_queue(const bounded_mpmc_queue&) = delete;

    bounded_mpmc_queue& operator=(const bounded_mpmc_queue&) = delete;

    bounded_mpmc_queue(bounded_mpmc_queue&&) = delete;

    bounded_mpmc_queue& operator=(bounded_mpmc_queue&&) = delete;

    // 入队: 成功 = true, 队满 = false (原值完好, 不触碰 Element)
    bool tryPush(T&& Element) {
        usize Position = EnqueuePos.load(std::memory_order_relaxed);
        cell* Cell;

        for (;;) {
            Cell       = &Buffer[Position & Mask];
            usize Seq  = Cell->Sequence.load(std::memory_order_acquire);
            auto  Diff = static_cast<std::intptr_t>(Seq) - static_cast<std::intptr_t>(Position);

            if (Diff == 0) {
                if (EnqueuePos.compare_exchange_weak(
                                                     Position,
                                                     Position + 1,
                                                     std::memory_order_relaxed
                                                    )) {
                    break;
                }
            }
            else if (Diff < 0) {
                return false; // 队满
            }
            else {
                Position = EnqueuePos.load(std::memory_order_relaxed);
            }
        }

        Cell->Data.emplace(std::move(Element));
        Cell->Sequence.store(Position + 1, std::memory_order_release);
        return true;
    }

    bool tryPush(const T& Element) {
        T Copy(Element);
        return tryPush(std::move(Copy));
    }

    std::optional<T> tryPop() {
        usize Position = DequeuePos.load(std::memory_order_relaxed);
        cell* Cell;

        for (;;) {
            Cell       = &Buffer[Position & Mask];
            usize Seq  = Cell->Sequence.load(std::memory_order_acquire);
            auto  diff = static_cast<std::intptr_t>(Seq)
                         - static_cast<std::intptr_t>(Position + 1);

            if (diff == 0) {
                if (DequeuePos.compare_exchange_weak(
                                                     Position,
                                                     Position + 1,
                                                     std::memory_order_relaxed
                                                    )) {
                    break;
                }
            }
            else if (diff < 0) {
                return std::nullopt; // 队空
            }
            else {
                Position = DequeuePos.load(std::memory_order_relaxed);
            }
        }

        T result = std::move(*Cell->Data);
        Cell->Data.reset();
        Cell->Sequence.store(Position + Capacity, std::memory_order_release);
        return result;
    }

    bool isFull() const noexcept {
        return (EnqueuePos.load(std::memory_order_relaxed) - DequeuePos.load(std::memory_order_relaxed)) == Capacity;
    }

    bool isEmptyApprox() const noexcept {
        return EnqueuePos.load(std::memory_order_relaxed) == DequeuePos.load(std::memory_order_relaxed);
    }

    usize getSizeApprox() const noexcept {
        usize Enq = EnqueuePos.load(std::memory_order_relaxed);
        usize Deq = DequeuePos.load(std::memory_order_relaxed);
        return Enq >= Deq ? Enq - Deq : 0;
    }

    static consteval usize capacity() {
        return Capacity;
    }
};

// ============================================================================
// 2. unbounded_mpmc_queue<T> — moodycamel 风格分段无界队列
// ============================================================================
// 语义保证:
//   - 每生产者独占一个 subqueue (生产端零竞争)
//   - 消费者轮询所有 subqueue
//   - 动态分配 block (BlockSize 槽位), 不回收 — 内存随入队总量增长
//   - tryPush 失败 = 生产者数上限耗尽 (极罕见, 原值完好)
//   - 元素类型要求: nothrow move constructible
// ============================================================================
template <typename T>
class unbounded_mpmc_queue {
    static constexpr usize BlockSize    = 32;
    static constexpr usize MaxProducers = 64;

    // ---- block: 固定槽位数, 不可重用 (消费完即弃) ----
    struct block {
        usize                BaseIdx;
        std::atomic<usize>   Sequence[BlockSize];
        alignas(T) std::byte Data[BlockSize][sizeof(T)];
        std::atomic<block*>  Next {nullptr};

        explicit block(usize Base)
            : BaseIdx(Base) {
            for (usize I = 0; I < BlockSize; ++I) {
                Sequence[I].store(Base + I, std::memory_order_relaxed);
            }
        }

        T* Slot(usize I) noexcept {
            return std::launder(reinterpret_cast<T*>(Data[I]));
        }
    };

    // ---- subqueue: 单生产者, 多消费者 ----
    struct subqueue {
        std::atomic<usize>  TailIdx {0}; // 仅生产者写
        std::atomic<usize>  HeadIdx {0}; // 多消费者 CAS
        std::atomic<block*> HeadBlock {nullptr};
        block*              TailBlock      = nullptr; // 生产者私有
        usize               TailBlockStart = SIZE_MAX;

        // 生产者调用 (独占写)
        void tryPush(T&& Element) {
            usize Position = TailIdx.load(std::memory_order_relaxed);
            TailIdx.store(Position + 1, std::memory_order_release);

            usize  BlockStart = Position - (Position % BlockSize);
            block* Block;
            if (TailBlock && TailBlockStart == BlockStart) {
                Block = TailBlock;
            }
            else {
                // TODO: 接入外部内存分配器
                block* NewBlock = new block(BlockStart);
                if (TailBlock) {
                    TailBlock->Next.store(NewBlock, std::memory_order_release);
                }
                else {
                    block* Expected = nullptr;
                    HeadBlock.compare_exchange_strong(
                                                      Expected,
                                                      NewBlock,
                                                      std::memory_order_acq_rel
                                                     );
                }
                TailBlock      = NewBlock;
                TailBlockStart = BlockStart;
                Block          = NewBlock;
            }

            usize Offset = Position % BlockSize;
            // TODO: 接入外部内存分配器
            new(Block->Slot(Offset)) T(std::move(Element));
            Block->Sequence[Offset].store(Position + 1, std::memory_order_release);
        }

        // 多消费者调用 (CAS 竞争 HeadIdx)
        std::optional<T> tryPop() {
            for (;;) {
                usize  Head  = HeadIdx.load(std::memory_order_relaxed);
                block* Block = findBlock(Head);
                if (!Block)
                    return std::nullopt;

                usize Offset = Head % BlockSize;
                usize Seq    = Block->Sequence[Offset].load(std::memory_order_acquire);

                if (Seq == Head + 1) {
                    if (HeadIdx.compare_exchange_weak(
                                                      Head,
                                                      Head + 1,
                                                      std::memory_order_acq_rel,
                                                      std::memory_order_relaxed
                                                     )) {
                        T Element = std::move(*Block->Slot(Offset));
                        std::destroy_at(Block->Slot(Offset));
                        Block->Sequence[Offset].store(Head + 2, std::memory_order_release);
                        return Element;
                    }
                }
                else if (Seq == Head + 2) {
                    // 竞态: 已被其他消费者消费, 推进 HeadIdx 并重试
                    HeadIdx.compare_exchange_weak(
                                                  Head,
                                                  Head + 1,
                                                  std::memory_order_relaxed,
                                                  std::memory_order_relaxed
                                                 );
                }
                else {
                    return std::nullopt; // 空闲, 视为空
                }
            }
        }

        // 从 HeadBlock 出发找到包含 Idx 的 block
        block* findBlock(usize Idx) {
            block* Current = HeadBlock.load(std::memory_order_acquire);
            while (Current && Idx >= Current->BaseIdx + BlockSize) {
                block* Next = Current->Next.load(std::memory_order_acquire);
                if (!Next)
                    return nullptr;
                if (HeadBlock.compare_exchange_weak(
                                                    Current,
                                                    Next,
                                                    std::memory_order_acq_rel,
                                                    std::memory_order_acquire
                                                   )) {
                    Current = Next;
                }
                else {
                    Current = HeadBlock.load(std::memory_order_acquire);
                }
            }
            return Current;
        }

        // 析构时清理 (假设无并发访问)
        void destroy() noexcept {
            block* Current = HeadBlock.load(std::memory_order_relaxed);
            while (Current) {
                for (usize I = 0; I < BlockSize; ++I) {
                    usize Seq = Current->Sequence[I].load(std::memory_order_relaxed);
                    if (Seq == Current->BaseIdx + I + 1) {
                        std::destroy_at(Current->Slot(I)); // 已构造未消费
                    }
                }
                block* Next = Current->Next.load(std::memory_order_relaxed);
                delete Current;
                Current = Next;
            }
        }
    };

    // ---- 全局状态 ----
    std::array<std::unique_ptr<subqueue>, MaxProducers> Subqueues;
    std::atomic<usize>                                  SubqueuesNumer {0};
    std::mutex                                          Mutex;
    std::atomic<usize>                                  ApproxSize {0};

    struct thread_cache {
        const unbounded_mpmc_queue* Owner       = nullptr;
        subqueue*                   Subqueue    = nullptr;
        usize                       ConsumerIdx = 0;
    };

    static inline thread_local thread_cache Cache {};

    subqueue* get_or_create_subqueue() {
        if (Cache.Owner == this && Cache.Subqueue)
            return Cache.Subqueue;

        std::lock_guard lock(Mutex);
        usize           N = SubqueuesNumer.load(std::memory_order_relaxed);
        if (N >= MaxProducers)
            return nullptr;

        auto      Subqueue = std::make_unique<subqueue>();
        subqueue* Raw      = Subqueue.get();
        Subqueues[N]       = std::move(Subqueue);
        SubqueuesNumer.store(N + 1, std::memory_order_release);

        Cache.Owner    = this;
        Cache.Subqueue = Raw;
        return Raw;
    }

public:
    using value_type = T;

    unbounded_mpmc_queue() = default;

    unbounded_mpmc_queue(const unbounded_mpmc_queue&) = delete;

    unbounded_mpmc_queue& operator=(const unbounded_mpmc_queue&) = delete;

    unbounded_mpmc_queue(unbounded_mpmc_queue&&) = delete;

    unbounded_mpmc_queue& operator=(unbounded_mpmc_queue&&) = delete;

    ~unbounded_mpmc_queue() {
        usize N = SubqueuesNumer.load(std::memory_order_relaxed);
        for (usize I = 0; I < N; ++I) {
            if (Subqueues[I])
                Subqueues[I]->destroy();
        }
    }

    bool tryPush(T&& Element) {
        subqueue* Subqueue = get_or_create_subqueue();
        if (!Subqueue)
            return false; // 生产者数达上限 (原值完好)
        Subqueue->tryPush(std::move(Element));
        ApproxSize.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    bool tryPush(const T& Element) {
        T Copy(Element);
        return tryPush(std::move(Copy));
    }

    std::optional<T> tryPop() {
        usize N = SubqueuesNumer.load(std::memory_order_acquire);
        if (N == 0)
            return std::nullopt;

        for (usize I = 0; I < N; ++I) {
            usize Idx = (Cache.ConsumerIdx + I) % N;
            if (auto Element = Subqueues[Idx]->tryPop()) {
                Cache.ConsumerIdx = (Idx + 1) % N;
                ApproxSize.fetch_sub(1, std::memory_order_relaxed);
                return Element;
            }
        }
        return std::nullopt;
    }

    bool isEmptyApprox() const noexcept {
        return ApproxSize.load(std::memory_order_relaxed) == 0;
    }

    usize getSizeApprox() const noexcept {
        return ApproxSize.load(std::memory_order_relaxed);
    }
};

// ============================================================================
// 3. 策略标签 + 统一入口
// ============================================================================
template <usize Capacity>
struct Vyukov {
    static constexpr usize capacity = Capacity;
};

struct Moody {
};

template <typename T, typename Policy>
class concurrent_queue;

template <typename T, usize Capacity>
class concurrent_queue<T, Vyukov<Capacity>>
    : public bounded_mpmc_queue<T, Capacity> {
public:
    using bounded_mpmc_queue<T, Capacity>::bounded_mpmc_queue;
};

template <typename T>
class concurrent_queue<T, Moody>
    : public unbounded_mpmc_queue<T> {
public:
    using unbounded_mpmc_queue<T>::unbounded_mpmc_queue;
};

template <typename T, usize Capacity = 1024>
using bounded_queue = concurrent_queue<T, Vyukov<Capacity>>;

template <typename T>
using unbounded_queue = concurrent_queue<T, Moody>;

template <typename Q>
concept core_queue = requires (Q& Queue, typename Q::value_type&& Element) {
    typename Q::value_type;
    { Queue.tryPush(std::move(Element)) } -> std::convertible_to<bool>;
    { Queue.tryPop() } -> std::same_as<std::optional<typename Q::value_type>>;
};

template <typename Q>
concept backpressure_queue =
    core_queue<Q> &&
    requires (const Q& Queue) {
        { Q::capacity() } -> std::convertible_to<usize>;
        { Queue.isFull() } -> std::convertible_to<bool>;
    };

static_assert(core_queue<bounded_mpmc_queue<i32, 64>>);
static_assert(core_queue<unbounded_mpmc_queue<i32>>);
static_assert(core_queue<concurrent_queue<i32, Vyukov<64>>>);
static_assert(core_queue<concurrent_queue<i32, Moody>>);
static_assert(backpressure_queue<bounded_mpmc_queue<i32, 64>>);
static_assert(backpressure_queue<concurrent_queue<i32, Vyukov<64>>>);
static_assert(!backpressure_queue<unbounded_mpmc_queue<i32>>);
static_assert(!backpressure_queue<concurrent_queue<i32, Moody>>);

template <core_queue Q>
usize drain(Q& Queue, auto&& Out) {
    usize Count = 0;
    while (auto Element = Queue.tryPop()) {
        *Out++ = std::move(*Element);
        ++Count;
    }
    return Count;
}

// 尝试入队一个, 有背压能力时自旋重试, 无背压能力时直接返回 false
template <core_queue Q>
bool pumpOneElement(Q& Queue, typename Q::value_type&& Element) {
    if (Queue.tryPush(std::move(Element)))
        return true;
    if constexpr (backpressure_queue<Q>) {
        while (!Queue.tryPush(std::move(Element))) {
            std::this_thread::yield();
        }
        return true;
    }
    return false;
}

template <core_queue Q>
usize pump(Q& Queue, auto&& Element) {
    using T     = typename Q::value_type;
    usize Count = 0;
    for (auto&& Elem : Element) {
        T Value = std::forward<decltype(Elem)>(Elem);
        if (pumpOneElement(Queue, std::move(Value))) {
            ++Count;
        }
        else {
            break; // 无背压能力, 资源异常, 停止
        }
    }
    return Count;
}
}
