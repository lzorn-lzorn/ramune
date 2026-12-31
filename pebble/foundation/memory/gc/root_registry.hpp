//
// root_registry.hpp — GC 根集登记(栈根/全局根)
//
// 精确 GC 的"根"组件: root_guard RAII 把任意 Ty*& 登记进全局根集,
// 标记阶段 forEach 遍历全部根并递归标记。link 存储由守卫对象提供
// (随栈帧生命周期), 登记表本身零堆分配。
//

#pragma once

#include <mutex>
#include <type_traits>

#include <foundation/type.hpp>

#include <foundation/memory/core/basics.hpp>

namespace pebble::foundation::memory {

class root_registry {
public:
    struct link {
        void** Slot{};
        link*  Next{};
    };

    [[nodiscard]] static root_registry& global() noexcept {
        static root_registry Registry;
        return Registry;
    }

    void add(link& Link, void** Slot) noexcept {
        Link.Slot = Slot;
        std::lock_guard Guard(Lock);
        Link.Next = Head;
        Head = &Link;
    }

    void remove(link& Link) noexcept {
        std::lock_guard Guard(Lock);
        link** Cursor = &Head;
        while (*Cursor) {
            if (*Cursor == &Link) {
                *Cursor = Link.Next;
                Link.Next = nullptr;
                Link.Slot = nullptr;
                return;
            }
            Cursor = &(*Cursor)->Next;
        }
    }

    // 遍历全部根(访客签名: void(void* Object))
    template<class Visitor>
    void forEach(Visitor&& Callback) const noexcept {
        std::lock_guard Guard(Lock);
        for (link* Link = Head; Link; Link = Link->Next) {
            if (void* Object = *Link->Slot) Callback(Object);
        }
    }

private:
    mutable spin_lock Lock{};
    link*            Head{};
};

/**
 * @brief RAII 栈根守卫: 存活期间把引用登记为 GC 根。
 * @code node* Node = gcNew<node>(Heap);
 *      root_guard<node*> Root(Node);   // 本作用域内 Node 为根
 */
template<class Ty>
class root_guard {
    static_assert(!std::is_const_v<Ty>, "root_guard: Ty must not be const");

public:
    explicit root_guard(Ty*& Ref) noexcept : Ref(Ref) {
        root_registry::global().add(Link, reinterpret_cast<void**>(&Ref));
    }
    ~root_guard() { root_registry::global().remove(Link); }

    root_guard(root_guard const&)            = delete;
    root_guard& operator=(root_guard const&) = delete;

    [[nodiscard]] Ty* get() const noexcept { return Ref; }

private:
    Ty*&               Ref;
    root_registry::link Link;
};

} // namespace pebble::foundation::memory
