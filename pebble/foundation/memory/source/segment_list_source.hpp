//
// segment_list_source.hpp — 多段不连续来源
//
// 把任意多个互不连续的区间一次性注册为来源; acquireSegment 按序取第一个
// 装得下的段单调切出。策略无需感知"多段" —— 合并只发生在段内, 由策略的
// segBase 判定, 与来源无关。
//

#pragma once

#include <array>
#include <foundation/type.hpp>

#include <foundation/memory/core/segment.hpp>
#include <foundation/memory/core/basics.hpp>

namespace pebble::foundation::memory {

template<usize MaxSegments = 8>
class segment_list_source {
    struct entry {
        segment Seg{};
        usize   Cursor{};
        bool    Used{};
    };

public:
    constexpr segment_list_source() = default;

    // CTAD: segment_list_source{seg1, seg2, ...}
    constexpr bool add(segment Seg) noexcept {
        if (Count >= MaxSegments || !Seg.isValid()) return false;
        Entries[Count++] = entry{Seg, 0, false};
        return true;
    }
    constexpr bool add(void* Base, usize Size) noexcept {
        return add(segment{static_cast<std::byte*>(Base), Size, this});
    }

    [[nodiscard]] segment acquireSegment(usize MinBytes, usize Align) noexcept {
        for (usize Index = 0; Index < Count; ++Index) {
            entry& Entry = Entries[Index];
            if (Entry.Used) continue;
            usize const Offset = alignUp(Entry.Cursor, Align);
            if (Offset > Entry.Seg.Size || MinBytes > Entry.Seg.Size - Offset) continue;
            Entry.Cursor = Entry.Seg.Size;
            Entry.Used = true;
            return segment{Entry.Seg.Base + Offset, Entry.Seg.Size - Offset, this};
        }
        return {};
    }

    constexpr void releaseSegment(segment Seg) noexcept {
        // 静态列表: 仅标记该段可重新切出(配合 reset 语义)
        for (usize Index = 0; Index < Count; ++Index) {
            if (Entries[Index].Seg.Base == Seg.Base && Entries[Index].Used) {
                Entries[Index].Cursor = 0;
                Entries[Index].Used = false;
                return;
            }
        }
    }

    [[nodiscard]] constexpr usize granularity() const noexcept { return 16; }

    constexpr void reset() noexcept {
        for (usize Index = 0; Index < Count; ++Index) {
            Entries[Index].Cursor = 0;
            Entries[Index].Used = false;
        }
    }

    [[nodiscard]] constexpr usize count() const noexcept { return Count; }

private:
    std::array<entry, MaxSegments> Entries{};
    usize Count{};
};

} // namespace pebble::foundation::memory
