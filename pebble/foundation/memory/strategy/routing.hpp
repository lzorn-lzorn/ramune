//
// routing.hpp — 按尺寸/对齐/生命周期路由的组合策略
//
// 把多个独立策略拼成"一个堆": 小对象走线程局部堆(thread_cache→中央池),
// 中对象走堆式自由链, 大/超对齐走系统直通。路由是纯编译期组合, 零开销。
// 中央池实例由 routing 持有并在构造期自动绑定线程缓存(TLS 惰性创建)。
// 释放按调用方尺寸主路由 + isOwnerOf() 归属校验 + 全策略兜底探测:
// 即使调用方给了错误尺寸也能正确释放(不泄漏、不污染)。
//

#pragma once

#include <foundation/memory/core/hints.hpp>
#include <foundation/memory/core/size_classes.hpp>
#include <foundation/memory/core/strategy.hpp>
#include <foundation/memory/strategy/thread_cache.hpp>
#include <foundation/type.hpp>

namespace pebble::foundation::memory {

// 模板参数(CentralPool/MediumStrategy/HugeStrategy)与成员(Central/Medium/Huge)
// 必须不同名: 同名成员在类作用域遮蔽模板参数([temp.local])。
template<central_pool CentralPool, alloc_strategy MediumStrategy, alloc_strategy HugeStrategy>
class routing {
public:
    static constexpr usize SmallLimit  = MaxSmallSize;        // 256KB
    static constexpr usize MediumLimit = 2 * 1024 * 1024;     // 2MB

    // 构造期绑定 TLS 线程局部堆的中央池引用(线程局部缓存按需惰性创建)
    routing() { thread_cache<CentralPool>::bindCentral(&Central); }

    routing(routing const&)            = delete;
    routing& operator=(routing const&) = delete;

    [[nodiscard]] void* allocate(usize Size, usize Align, alloc_hints const& Hints) {
        if (Size <= SmallLimit && Align <= SmallAlign) [[likely]] {
            return thread_cache<CentralPool>::self().allocate(Size, Align, Hints);
        }
        if (Size <= MediumLimit && Align <= SmallAlign) {
            return Medium.allocate(Size, Align, Hints);
        }
        return Huge.allocate(Size, Align, Hints);
    }

    void deallocate(void* Ptr, usize Size, usize Align) noexcept {
        if (!Ptr) return;
        // 主路由 + 归属校验(小对象经无锁页表反查, 不信任调用方尺寸)
        if (Size <= SmallLimit && Align <= SmallAlign && isOwnedBySmall(Ptr)) {
            thread_cache<CentralPool>::self().deallocate(Ptr, Size, Align);
            return;
        }
        if (Size <= MediumLimit && Align <= SmallAlign && Medium.isOwnerOf(Ptr)) {
            Medium.deallocate(Ptr, Size, Align);
            return;
        }
        if (Huge.isOwnerOf(Ptr)) {
            Huge.deallocate(Ptr, Size, Align);
            return;
        }
        // 兜底: 尺寸与指针不匹配时逐个探测, 保证正确释放
        if (isOwnedBySmall(Ptr)) {
            thread_cache<CentralPool>::self().deallocate(Ptr, Size, Align);
            return;
        }
        if (Medium.isOwnerOf(Ptr)) { Medium.deallocate(Ptr, Size, Align); return; }
    }

    [[nodiscard]] usize usableSize(void* Ptr) const noexcept {
        if (usize S = getSmallUsableSize(Ptr)) return S;
        if (usize S = Medium.usableSize(Ptr)) return S;
        return Huge.usableSize(Ptr);
    }

    [[nodiscard]] bool isOwnerOf(void* Ptr) const noexcept {
        return isOwnedBySmall(Ptr) || Medium.isOwnerOf(Ptr) || Huge.isOwnerOf(Ptr);
    }

    void reset() noexcept {
        thread_cache<CentralPool>::flushThreadIfExists();  // 当前线程排水
        if constexpr (resettable<CentralPool>) Central.reset();
        if constexpr (resettable<MediumStrategy>) Medium.reset();
        if constexpr (resettable<HugeStrategy>) Huge.reset();
    }

    // 观测入口(监控/测试用)
    [[nodiscard]] CentralPool& central() noexcept { return Central; }
    [[nodiscard]] MediumStrategy& medium() noexcept { return Medium; }
    [[nodiscard]] HugeStrategy& huge() noexcept { return Huge; }

private:
    [[nodiscard]] bool isOwnedBySmall(void* Ptr) const noexcept {
        return Central.probeBlock(Ptr).Valid;
    }
    [[nodiscard]] usize getSmallUsableSize(void* Ptr) const noexcept {
        block_info const Info = Central.probeBlock(Ptr);
        return Info.Valid ? Info.BlockSize : 0;
    }

    CentralPool     Central{};
    MediumStrategy  Medium{};
    HugeStrategy    Huge{};
};

} // namespace pebble::foundation::memory
