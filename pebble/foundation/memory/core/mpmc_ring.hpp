//
// mpmc_ring.hpp — 自包含无锁 MPMC 有界环(Vyukov 算法)
//
// 仅标准库依赖; 供 UAF 隔离队列等"跨线程无锁投递"场景使用。
// 容量为 2 的幂; 元素要求平凡可拷贝(quarantine_entry 等 POD)。
//

#pragma once

#include <array>
#include <atomic>
#include <type_traits>
#include <utility>

#include <foundation/type.hpp>

#include <foundation/memory/core/basics.hpp>

namespace pebble::foundation::memory {

template<class Ty, usize Capacity>
    requires (Capacity >= 2 && (Capacity & (Capacity - 1)) == 0)
class mpmc_ring {
    static_assert(std::is_trivially_copyable_v<Ty> && std::is_trivially_destructible_v<Ty>,
                  "mpmc_ring: Ty must be trivially copyable");

    struct cell {
        std::atomic<usize> Seq{};
        Ty                 Data{};
    };

    static constexpr usize Mask = Capacity - 1;

    alignas(CacheLineSize) cell               Cells[Capacity]{};
    alignas(CacheLineSize) std::atomic<usize> EnqueuePos{0};
    alignas(CacheLineSize) std::atomic<usize> DequeuePos{0};

public:
    mpmc_ring() {
        for (usize Index = 0; Index < Capacity; ++Index) {
            Cells[Index].Seq.store(Index, std::memory_order_relaxed);
        }
    }
    mpmc_ring(mpmc_ring const&)            = delete;
    mpmc_ring& operator=(mpmc_ring const&) = delete;

    // 入队: 满返回 false, 原值保持完好
    bool tryPush(Ty const& Value) noexcept {
        usize Pos = EnqueuePos.load(std::memory_order_relaxed);
        for (;;) {
            cell* Cell = &Cells[Pos & Mask];
            usize const Seq = Cell->Seq.load(std::memory_order_acquire);
            i64 const Diff = static_cast<i64>(Seq - Pos);
            if (Diff == 0) {
                if (EnqueuePos.compare_exchange_weak(Pos, Pos + 1,
                        std::memory_order_relaxed, std::memory_order_relaxed)) {
                    Cell->Data = Value;
                    Cell->Seq.store(Pos + 1, std::memory_order_release);
                    return true;
                }
            } else if (Diff < 0) {
                return false;  // 满
            } else {
                Pos = EnqueuePos.load(std::memory_order_relaxed);
            }
        }
    }

    // 出队: 空返回 false
    bool tryPop(Ty& Out) noexcept {
        usize Pos = DequeuePos.load(std::memory_order_relaxed);
        for (;;) {
            cell* Cell = &Cells[Pos & Mask];
            usize const Seq = Cell->Seq.load(std::memory_order_acquire);
            i64 const Diff = static_cast<i64>(Seq - Pos);
            if (Diff == 1) {
                if (DequeuePos.compare_exchange_weak(Pos, Pos + 1,
                        std::memory_order_relaxed, std::memory_order_relaxed)) {
                    Out = std::move(Cell->Data);
                    Cell->Seq.store(Pos + Capacity, std::memory_order_release);
                    return true;
                }
            } else if (Diff == 0) {
                return false;  // 空
            } else {
                Pos = DequeuePos.load(std::memory_order_relaxed);
            }
        }
    }
};

} // namespace pebble::foundation::memory
