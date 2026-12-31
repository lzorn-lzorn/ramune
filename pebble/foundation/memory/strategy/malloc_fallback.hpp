//
// malloc_fallback.hpp — 超大/超对齐对象直通系统堆
//
// 唯一携带 per-block 头的策略: 头 24B 固定位于用户指针前 sizeof(header)
// 字节处(与 Align 无关), 记录 {Magic, Size, Base} —— deallocate 无需调用方
// 尺寸/对齐即可还原, 且先校验 8 字节魔数; free 前清除魔数, 双重释放/陌生
// 指针在块未被 libc 复用的前提下拒绝执行 std::free(尽力防护, 复用后仍属 UB)。
// 超对齐由块首 pad 吸收, 整体超配上限 ≈ Align。
// 请求尺寸 > 4GB 亦正确(Size 字段为 usize); 仅超 usize 可表示范围时返回空。
//

#pragma once

#include <cstdlib>

#include <foundation/memory/core/hints.hpp>
#include <foundation/type.hpp>

namespace pebble::foundation::memory {

class malloc_fallback_strategy {
    // 24B 头, 位于用户指针前 sizeof(header) 处; 无 alignas 要求(地址自 16 对齐)
    struct header {
        u64   Magic{};
        usize Size{};
        void* Base{};
    };
    static constexpr u64 Magic = 0x4D414C4C46414C4Cull;  // "MALLFALL"

public:
    [[nodiscard]] void* allocate(usize Size, usize Align, alloc_hints const& = {}) {
        if (Size == 0) [[unlikely]] return nullptr;
        // 布局 [pad][Header 24B][user]: user = alignUp(raw + 24, Align),
        // 头恒在 user - 24。整体超配 sizeof(header) + Align(防回绕)。
        usize const Total = sizeof(header) + Align + Size;
        if (Total < Size) [[unlikely]] return nullptr;  // 加法回绕: 请求不可表示
        void* Raw = std::malloc(Total);
        if (!Raw) return nullptr;

        void* User = reinterpret_cast<void*>(
            alignUp(reinterpret_cast<u64>(Raw) + sizeof(header), Align));
        auto* Header = reinterpret_cast<header*>(User) - 1;
        Header->Magic = Magic;
        Header->Size = Size;
        Header->Base = Raw;
        return User;
    }

    void deallocate(void* Ptr, usize, usize) noexcept {
        if (!Ptr) return;
        auto* Header = reinterpret_cast<header*>(Ptr) - 1;
        if (Header->Magic != Magic) return;  // 双重释放/陌生指针: 拒绝, 不 free
        Header->Magic = 0;                   // free 前清魔数: 块不被 libc 复用也能拒绝二次释放
        std::free(Header->Base);
    }

    [[nodiscard]] usize usableSize(void* Ptr) const noexcept {
        if (!Ptr || !isOwnerOf(Ptr)) return 0;
        return (reinterpret_cast<header const*>(Ptr) - 1)->Size;
    }

    // 注: 与一切"头内嵌"方案相同, 此处必须解引用 Ptr-24 —— 对未映射地址的
    // 陌生指针仍有读风险; 8 字节魔数把误判概率降到 2^-64。
    [[nodiscard]] bool isOwnerOf(void* Ptr) const noexcept {
        if (!Ptr) return false;
        return (reinterpret_cast<header const*>(Ptr) - 1)->Magic == Magic;
    }

    void reset() noexcept {}  // 直通系统: 无整体回收语义
};

} // namespace pebble::foundation::memory
