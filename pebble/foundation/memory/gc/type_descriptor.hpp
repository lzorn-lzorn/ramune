//
// type_descriptor.hpp — GC 类型描述(对象内指针字段布局)与注册表
//
// 精确 GC 的"对象布局"基础组件: 注册 Ty 的指针字段偏移表, 后续标记-清扫
// 即可按描述符追踪对象引用。未注册类型返回 Id 0(保守扫描兜底)。
//

#pragma once

#include <array>
#include <atomic>

#include <foundation/type.hpp>

namespace pebble::foundation::memory {

struct type_descriptor {
    u32        Size{};
    u16        PointerCount{};
    u16        Id{};
    u32 const* PointerOffsets{};  // 相对对象基址的指针字段偏移(静态存储)
};

class type_registry {
public:
    static constexpr u16 MaxTypes = 256;

    [[nodiscard]] static type_registry& instance() noexcept {
        static type_registry Registry;
        return Registry;
    }

    // 首次注册分配稳定 Id(同一 Ty 多次注册幂等, 由宏保证单次执行)
    u16 registerType(type_descriptor const& Desc) noexcept {
        u16 const Id = NextId.fetch_add(1, std::memory_order_relaxed);
        if (Id >= MaxTypes) return 0;
        Types[Id] = Desc;
        Types[Id].Id = Id;
        return Id;
    }

    [[nodiscard]] type_descriptor const* getById(u16 Id) const noexcept {
        return Id < MaxTypes && Types[Id].Size != 0 ? &Types[Id] : nullptr;
    }

private:
    std::array<type_descriptor, MaxTypes> Types{};
    std::atomic<u16>                      NextId{1};  // 0 = 未注册(保守)
};

// 主模板: 未注册类型返回 0; 用户以 NEWMEM_GC_TYPE / NEWMEM_GC_TYPE_PTRS 特化
template<class Ty>
inline u16 typeIdOf() noexcept { return 0; }

} // namespace pebble::foundation::memory

/**
 * 注册无指针字段的 GC 类型(叶子对象)。
 * @code struct vec3 { float X, Y, Z; }; NEWMEM_GC_TYPE(vec3);
 */
#define NEWMEM_GC_TYPE(T)                                                         \
    template<> inline u16 pebble::foundation::memory::typeIdOf<T>() noexcept {    \
        static u16 const Id = [] {                                                \
            return pebble::foundation::memory::type_registry::instance().registerType( \
                pebble::foundation::memory::type_descriptor{static_cast<u32>(sizeof(T)), 0, 0, nullptr}); \
        }();                                                                      \
        return Id;                                                                \
    }

/**
 * 注册带指针字段的 GC 类型(精确追踪)。
 * @code struct node { node* Next; i32 Value; }; NEWMEM_GC_TYPE_PTRS(node, offsetof(node, Next));
 */
#define NEWMEM_GC_TYPE_PTRS(T, ...)                                               \
    template<> inline u16 pebble::foundation::memory::typeIdOf<T>() noexcept {    \
        static u32 const Offsets[] = { __VA_ARGS__ };                             \
        static u16 const Id = [] {                                                \
            return pebble::foundation::memory::type_registry::instance().registerType( \
                pebble::foundation::memory::type_descriptor{static_cast<u32>(sizeof(T)), \
                    static_cast<u16>(sizeof(Offsets) / sizeof(u32)),              \
                    0, Offsets});                                                 \
        }();                                                                      \
        return Id;                                                                \
    }
