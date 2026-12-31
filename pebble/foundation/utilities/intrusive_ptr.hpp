#pragma once
// ============================================================================
// intrusive_ptr.hpp — 头文件 only 的侵入式引用计数智能指针 (C++20)
// ============================================================================
//
// 独立实现: 未复制 Boost 源码, 但 API 与语义对齐 Boost.SmartPtr 的
// boost::intrusive_ptr (1.87), 特别是 ADL 计数协议 incIntrusiveRefCounter /
// decIntrusiveRefCounter 与 Boost 完全一致, 双方计数器与指针类型可互操作,
// 因此不引入 Boost Software License 义务 (差异清单见本目录 README.md).
//
// 关键不变量:
//   1. intrusive_ptr<Ty> 只保存一个 Ty* 成员, sizeof(intrusive_ptr<Ty>) == sizeof(Ty*);
//      无分离式控制块、无额外堆分配;
//   2. 指针非空 <=> 本对象持有一份引用; 增/减计数一律通过非限定调用
//      (ADL) 访问用户提供的 incIntrusiveRefCounter / decIntrusiveRefCounter,
//      二者必须为 noexcept (否则 std::terminate), 且 release 负责 delete;
//   3. 拷贝 +1, 移动 +0, 析构/reset -1; 赋值走 copy-and-swap, 因此自赋值与
//      reset(get()) 安全;
//   4. 本类型自身不加锁; 跨线程并发安全由计数实现保证 (intrusive_ref_counter
//      <Derived, true> 用 std::atomic, <Derived, false> 仅限单线程);
//   5. 不提供 weak_ptr; 循环引用会导致泄漏, 由使用方负责打破;
//   6. 空指针解引用经 raise 抛 std::logic_error (无异常构建下先经
//      GErrorObserver 记录再 abort), 非 Boost 的未定义行为; 非空路径无分支开销.

#include <atomic>
#include <cassert>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <type_traits>
#include <utility>

#include <foundation/common.hpp>
#include <foundation/exception.hpp>

namespace pebble::foundation {
/**
 * @brief 侵入式计数协议约束
 * @tparam Ty 被指向类型 (可为 const 限定)
 * @note 经非限定调用 (ADL) 检查 Ty 的关联命名空间中是否存在
 *       incIntrusiveRefCounter(Ty*) 与 decIntrusiveRefCounter(Ty*);
 *       满足该 concept 的类型即可安全用于 intrusive_ptr<Ty>.
 *       类模板本身不做该约束 (对齐 Boost, 允许 Ty 为不完整类型),
 *       该 concept 供使用方自查/静态断言.
 */
template<typename Ty>
concept intrusive_ref_countable = requires(Ty* Pointer) {
    incIntrusiveRefCounter(Pointer);
    decIntrusiveRefCounter(Pointer);
};

// 前置声明: intrusive_ref_counter 的 ADL 入口与其类定义互相引用.
template<typename Derived, bool IsThreadSafe = true>
class intrusive_ref_counter;

template<typename Derived, bool IsThreadSafe>
void incIntrusiveRefCounter(intrusive_ref_counter<Derived, IsThreadSafe> const* Pointer) noexcept;

template<typename Derived, bool IsThreadSafe>
void decIntrusiveRefCounter(intrusive_ref_counter<Derived, IsThreadSafe> const* Pointer) noexcept;

/**
 * @brief CRTP 侵入式引用计数基类
 * @tparam Derived 派生类 (CRTP 参数)
 * @tparam IsThreadSafe true 用 std::atomic 计数 (默认, 跨线程共享安全);
 *                    false 用普通整数计数 (仅限单线程, 无原子开销)
 * @note 计数从 0 开始; 拷贝构造将计数重置为 0, 拷贝赋值不传播计数,
 *       因此对象被引用期间不应拷贝/移动对象本体.
 *       析构为 protected: 只允许经 decIntrusiveRefCounter 以
 *       delete static_cast<Derived const*>(...) 的形式销毁, 派生类析构
 *       必须从该自由函数可见 (通常为 public).
 *       派生类无需再写任何函数: ADL 经基类所在命名空间 (pebble::foundation) 找到
 *       incIntrusiveRefCounter / decIntrusiveRefCounter.
 *       与 boost::intrusive_ref_counter 协议一致, 可互操作.
 */
template<typename Derived, bool IsThreadSafe>
class intrusive_ref_counter {
    using counter_type = std::conditional_t<IsThreadSafe, std::atomic<uint32_t>, uint32_t>;

    // mutable: 允许经 const 指针 (intrusive_ptr<Derived const>) 修改计数;
    // 实际对象本身并非 const, 仅智能指针类型带 const 限定.
    mutable counter_type RefCount = 0;

    friend void incIntrusiveRefCounter<Derived, IsThreadSafe>(intrusive_ref_counter const* Pointer) noexcept;

    friend void decIntrusiveRefCounter<Derived, IsThreadSafe>(intrusive_ref_counter const* Pointer) noexcept;

public:
    constexpr intrusive_ref_counter() noexcept = default;

    // 拷贝构造将计数重置为 0: 新对象不继承旧对象的引用.
    constexpr intrusive_ref_counter(intrusive_ref_counter const &) noexcept : RefCount(0) {
    }

    // 拷贝赋值不传播计数.
    constexpr intrusive_ref_counter &operator=(intrusive_ref_counter const &) noexcept {
        return *this;
    }

    /**
     * @brief 查询当前引用计数
     */
    [[nodiscard]] constexpr uint32_t use_count() const noexcept {
        if constexpr (IsThreadSafe)
            return RefCount.load(std::memory_order_relaxed);
        else
            return RefCount;
    }

protected:
    constexpr ~intrusive_ref_counter() = default;
};

/**
 * @brief 计数协议入口: 引用计数 +1 (协议名与 Boost 完全一致, 不可改名)
 * @param Pointer 被计数对象基类指针 (非空)
 */
template<typename Derived, bool IsThreadSafe>
void incIntrusiveRefCounter(intrusive_ref_counter<Derived, IsThreadSafe> const* Pointer) noexcept {
    if constexpr (IsThreadSafe)
        Pointer->RefCount.fetch_add(1, std::memory_order_relaxed);
    else
        ++Pointer->RefCount;
}

/**
 * @brief 计数协议入口: 引用计数 -1, 归零时销毁对象 (协议名与 Boost 完全一致)
 * @param Pointer 被计数对象基类指针 (非空)
 * @note 计数下溢(无对应引用却调用 dec)为调用方契约错误: 协议必须 noexcept,
 *       无法经 raise 报告, 故 debug 构建用 assert 拦截; release 构建与 Boost
 *       一致保持静默(计数回绕, 对象泄漏但不二次释放).
 */
template<typename Derived, bool IsThreadSafe>
void decIntrusiveRefCounter(intrusive_ref_counter<Derived, IsThreadSafe> const* Pointer) noexcept {
    if constexpr (IsThreadSafe) {
        assert(Pointer->RefCount.load(std::memory_order_relaxed) > 0);
    } else {
        assert(Pointer->RefCount > 0);
    }

    bool const IsLastReference = [&]() noexcept {
        if constexpr (IsThreadSafe)
            // fetch_sub 返回旧值: 旧值 == 1 即本引用是最后一个;
            // acq_rel 保证"计数归零"与"该线程此前对该对象的全部访问"正确排序.
            return Pointer->RefCount.fetch_sub(1, std::memory_order_acq_rel) == 1;
        else
            return --Pointer->RefCount == 0;
    }();

    if (IsLastReference) {
        // TODO: 这里应该使用全局 delete 释放吗
        delete static_cast<Derived const *>(Pointer);
    }
}

/**
 * @brief 侵入式引用计数智能指针 (对齐 boost::intrusive_ptr)
 * @tparam Ty 被指向类型, 可为 const 限定 (intrusive_ptr<Widget const>)
 * @note 只保存一个 Ty*; 引用计数经 ADL 调用 incIntrusiveRefCounter /
 *       decIntrusiveRefCounter (必须 noexcept, release 负责 delete).
 *       同一 intrusive_ptr 对象不得被多线程同时修改; 不同对象共享同一
 *       被指向对象时, 并发安全由计数实现保证 (见 intrusive_ref_counter).
 *       空指针解引用抛 std::logic_error (见文件头注释).
 */
template<typename Ty>
class intrusive_ptr {
    template<typename From>
    friend class intrusive_ptr;
    Ty* Pointer = nullptr;
public:
    using element_type = Ty;
    using pointer      = Ty*;

    constexpr intrusive_ptr() noexcept = default;

    constexpr intrusive_ptr(std::nullptr_t) noexcept {
    }

    /**
     * @brief 从裸指针构造 (隐式, 对齐 Boost)
     * @param RawPointer 被管理指针; 可为空
     * @param AddRef true 为该指针增加一次引用 (默认);
     *               false 接管调用方持有的现有引用, 不增加
     */
    constexpr intrusive_ptr(Ty* RawPointer, bool AddRef = true) noexcept : Pointer(RawPointer) {
        if (Pointer != nullptr && AddRef) {
            incIntrusiveRefCounter(Pointer);
        }
    }

    // 拷贝: 引用计数 +1.
    constexpr intrusive_ptr(intrusive_ptr const &Other) noexcept : Pointer(Other.Pointer) {
        if (Pointer != nullptr) {
            incIntrusiveRefCounter(Pointer);
        }
    }

    // 移动: 引用计数不变, 源置空.
    constexpr intrusive_ptr(intrusive_ptr &&Other) noexcept : Pointer(Other.Pointer) {
        Other.Pointer = nullptr;
    }

    /**
     * @brief 兼容转换构造: intrusive_ptr<From> -> intrusive_ptr<Ty>
     * @tparam From 源被指向类型
     * @note 仅当 From* 可转换为 Ty* 时参与重载; 计数经 Ty* 的 ADL 完成
     *       (派生类须在其关联命名空间提供匹配的重载).
     */
    template<typename From>
        requires(!std::same_as<From, Ty> && std::convertible_to<From *, Ty *>)
    constexpr intrusive_ptr(intrusive_ptr<From> const &Other) noexcept : Pointer(Other.Pointer) {
        if (Pointer != nullptr) {
            incIntrusiveRefCounter(Pointer);
        }
    }

    template<typename From>
        requires(!std::same_as<From, Ty> && std::convertible_to<From *, Ty *>)
    constexpr intrusive_ptr(intrusive_ptr<From> &&Other) noexcept : Pointer(Other.Pointer) {
        Other.Pointer = nullptr;
    }

    constexpr ~intrusive_ptr() {
        if (Pointer != nullptr)
            decIntrusiveRefCounter(Pointer);
    }

    // 赋值统一走 copy-and-swap: 先增后减, 自赋值与 reset(get()) 均安全;
    // 若 Other 与本对象持有同一指针, 临时对象先 +1 保证中途不释放.
    constexpr intrusive_ptr &operator=(intrusive_ptr const &Other) noexcept {
        intrusive_ptr(Other).swap(*this);
        return *this;
    }

    template<typename From>
        requires(!std::same_as<From, Ty> && std::convertible_to<From *, Ty *>)
    constexpr intrusive_ptr &operator=(intrusive_ptr<From> const &Other) noexcept {
        intrusive_ptr(Other).swap(*this);
        return *this;
    }

    constexpr intrusive_ptr &operator=(intrusive_ptr &&Other) noexcept {
        intrusive_ptr(std::move(Other)).swap(*this);
        return *this;
    }

    template<typename From>
        requires(!std::same_as<From, Ty> && std::convertible_to<From *, Ty *>)
    constexpr intrusive_ptr &operator=(intrusive_ptr<From> &&Other) noexcept {
        intrusive_ptr(std::move(Other)).swap(*this);
        return *this;
    }

    constexpr intrusive_ptr &operator=(Ty* RawPointer) noexcept {
        intrusive_ptr(RawPointer).swap(*this);
        return *this;
    }

    /**
     * @brief 释放当前引用 (若持有)
     */
    constexpr void reset() noexcept {
        intrusive_ptr().swap(*this);
    }

    /**
     * @brief 替换为新的裸指针
     * @param RawPointer 新指针; 可为空
     * @param AddRef true 为新指针增加一次引用 (默认);
     *               false 接管调用方持有的现有引用, 不增加
     * @note reset(get()) (默认 AddRef=true) 安全: 临时对象先 +1 再与旧引用
     *       相抵, 不会误释放. reset(get(), false) 会把本对象自身持有的那份
     *       引用当作"接管对象"交还给临时对象并释放, 属调用方契约错误.
     */
    constexpr void reset(Ty* RawPointer, bool AddRef = true) noexcept {
        intrusive_ptr(RawPointer, AddRef).swap(*this);
    }

    /**
     * @brief 交出裸指针并放弃所有权 (不改变引用计数, 对齐 Boost 1.80+)
     * @return 原持有的裸指针, 可为空
     */
    [[nodiscard]] constexpr Ty *detach() noexcept {
        return std::exchange(Pointer, static_cast<Ty *>(nullptr));
    }

    /**
     * @brief 取裸指针 (O(1))
     * @return 持有的裸指针, 可为空
     */
    [[nodiscard]] constexpr Ty *get() const noexcept {
        return Pointer;
    }

    // 空指针解引用经 raise 抛 std::logic_error (无异常构建下 abort);
    // 非空路径无分支开销 (与 Boost 的未定义行为不同, 提供检查).
    constexpr Ty &operator*() const {
        if (Pointer == nullptr) [[unlikely]] {
            raiseLogicError("intrusive_ptr: 空指针解引用");
        }
        return *Pointer;
    }

    constexpr Ty *operator->() const {
        if (Pointer == nullptr) [[unlikely]] {
            raiseLogicError("intrusive_ptr: 空指针解引用");
        }
        return Pointer;
    }

    constexpr explicit operator bool() const noexcept {
        return Pointer != nullptr;
    }

    // 只交换裸指针, 不触碰引用计数.
    constexpr void swap(intrusive_ptr &Other) noexcept {
        Ty* const Temporary = Pointer;
        Pointer             = Other.Pointer;
        Other.Pointer       = Temporary;
    }
};

template<typename Ty, typename Ut>
[[nodiscard]] constexpr bool operator==(intrusive_ptr<Ty> const &Lhs, intrusive_ptr<Ut> const &Rhs) noexcept {
    return Lhs.get() == Rhs.get();
}

template<typename Ty, typename Ut>
[[nodiscard]] constexpr bool operator==(intrusive_ptr<Ty> const &Lhs, Ut* Rhs) noexcept {
    return Lhs.get() == Rhs;
}

template<typename Ty, typename Ut>
[[nodiscard]] constexpr bool operator==(Ty* Lhs, intrusive_ptr<Ut> const &Rhs) noexcept {
    return Lhs == Rhs.get();
}

template<typename Ty>
[[nodiscard]] constexpr bool operator==(intrusive_ptr<Ty> const &Lhs, std::nullptr_t) noexcept {
    return Lhs.get() == nullptr;
}

template<typename Ty>
[[nodiscard]] constexpr bool operator==(std::nullptr_t, intrusive_ptr<Ty> const &Rhs) noexcept {
    return Rhs.get() == nullptr;
}

template<typename Ty, typename Ut>
[[nodiscard]] constexpr auto operator<=>(intrusive_ptr<Ty> const &Lhs, intrusive_ptr<Ut> const &Rhs) noexcept {
    return std::compare_three_way()(Lhs.get(), Rhs.get());
}

template<typename Ty, typename Ut>
[[nodiscard]] constexpr auto operator<=>(intrusive_ptr<Ty> const &Lhs, Ut* Rhs) noexcept {
    return std::compare_three_way()(Lhs.get(), Rhs);
}

template<typename Ty, typename Ut>
[[nodiscard]] constexpr auto operator<=>(Ty* Lhs, intrusive_ptr<Ut> const &Rhs) noexcept {
    return std::compare_three_way()(Lhs, Rhs.get());
}

template<typename Ty>
[[nodiscard]] constexpr auto operator<=>(intrusive_ptr<Ty> const &Lhs, std::nullptr_t) noexcept {
    return std::compare_three_way()(Lhs.get(), static_cast<Ty *>(nullptr));
}

template<typename Ty>
[[nodiscard]] constexpr auto operator<=>(std::nullptr_t, intrusive_ptr<Ty> const &Rhs) noexcept {
    return std::compare_three_way()(static_cast<Ty *>(nullptr), Rhs.get());
}

// 非成员 swap: 直接交换裸指针, 比经移动构造的 std::swap 少一次临时构造.
template<typename Ty>
constexpr void swap(intrusive_ptr<Ty> &Lhs, intrusive_ptr<Ty> &Rhs) noexcept {
    Lhs.swap(Rhs);
}

// ---------------------------------------------------------------------------
// 指针转换 (对齐 Boost): 结果经转换构造 +1, 计数语义与普通拷贝一致.
// ---------------------------------------------------------------------------

/**
 * @brief static_cast 对应的侵入式指针转换
 * @tparam Target 目标被指向类型
 * @tparam Source 源被指向类型
 * @param Pointer 源指针
 * @return 转换后指针 (增加一次引用)
 */
template<typename Target, typename Source>
[[nodiscard]] intrusive_ptr<Target> static_pointer_cast(intrusive_ptr<Source> const &Pointer) noexcept {
    return intrusive_ptr<Target>(static_cast<Target *>(Pointer.get()));
}

/**
 * @brief const_cast 对应的侵入式指针转换
 * @tparam Target 目标被指向类型
 * @tparam Source 源被指向类型
 * @param Pointer 源指针
 * @return 转换后指针 (增加一次引用)
 */
template<typename Target, typename Source>
[[nodiscard]] intrusive_ptr<Target> const_pointer_cast(intrusive_ptr<Source> const &Pointer) noexcept {
    return intrusive_ptr<Target>(const_cast<Target *>(Pointer.get()));
}

/**
 * @brief dynamic_cast 对应的侵入式指针转换
 * @tparam Target 目标被指向类型
 * @tparam Source 源被指向类型 (须为多态类型)
 * @param Pointer 源指针
 * @return 转换后指针; 转换失败返回空指针 (不产生引用)
 */
template<typename Target, typename Source>
[[nodiscard]] intrusive_ptr<Target> dynamic_pointer_cast(intrusive_ptr<Source> const &Pointer) noexcept {
    if (Target* const Casted = dynamic_cast<Target *>(Pointer.get()))
        return intrusive_ptr<Target>(Casted);
    return intrusive_ptr<Target>();
}
} // namespace pebble::foundation

// std::hash: 哈希裸指针地址 (std::hash<Ty*> 自 C++17 为 constexpr).
template<typename Ty>
struct std::hash<pebble::foundation::intrusive_ptr<Ty> > {
    [[nodiscard]] constexpr size_t operator()(pebble::foundation::intrusive_ptr<Ty> const &Pointer) const noexcept {
        return std::hash<Ty *>{}(Pointer.get());
    }
};
