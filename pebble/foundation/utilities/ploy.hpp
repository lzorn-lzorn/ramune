#pragma once
// ============================================================================
// ploy.hpp — 基于 vtable 的值语义类型擦除容器 (C++23)
// ============================================================================
//
// 独立实现: 未复制 folly 源码, 但架构对齐 folly::Poly 的
// interface / Members / vtable / archetype 设计 (接口继承、多接口分发、
// 小对象内嵌存储等语义一致), 设计取舍见文件内注释.
//
// 关键不变量:
//   1. ploy<Interface> 只保存一个 16 字节数据区(与两个 double 等大, SBO)与
//      一个 vtable 指针, sizeof(ploy<I>) == sizeof(void*) * 3;
//   2. 可内嵌存储的条件: 非引用, sizeof <= 16, alignof <= 8, 且
//      nothrow 移动构造; 其余情况经引擎分配器
//      pebble::foundation::memory::heap 分配/释放(失败经 raiseBadAlloc);
//   3. vtable 指针为空 <=> ploy 为空; 空 ploy 的成员调用抛 bad_ploy_access,
//      ployCast 类型不符抛 bad_ploy_cast(均经引擎异常系统 raise, 无异常
//      构建下先经 GErrorObserver 记录再 abort);
//   4. 拷贝经 vtable 的 CopyTo, 移动经 MoveTo(不抛异常), 析构经 Destroy;
//      赋值走 copy-and-swap, 自赋值安全; swap 只交换字节与 vtable 指针;
//   5. 每个接口方法一行分发: i32 foo() const { return ployCall<0>(*this); }
//      绑定列表由 Members<Ty> = ploy_members<&Ty::foo, ...> 给出;
//   6. 接口继承经 ploy_extends<...>: ploy<IBar> 可隐式转换为 ploy<IFoo>;
//      多接口分发经 ploy_self<Base> 形参(运行时类型校验, 不符抛
//      bad_ploy_cast);
//   7. ploy<Interface> 的可拷贝性由 Interface 本体的拷贝构造决定: 删除
//      接口的拷贝构造即禁止拷贝该 ploy(存储不可拷贝类型的标准做法).
//
// 用法示例:
//   struct i_shape {
//       template <typename Base>
//       struct Interface : Base {
//           i32 area() const { return pebble::foundation::ployCall<0>(*this); }
//           void scale(i32 Factor) { pebble::foundation::ployCall<1>(*this, Factor); }
//       };
//       template <typename Ty>
//       using Members = pebble::foundation::ploy_members<&Ty::area, &Ty::scale>;
//   };
//
//   ploy<i_shape> Shape = circle{10};            // 隐式构造, 值语义
//   i32 Area = Shape.area();                     // 经 vtable 分发
//   auto& Circle = ployCast<circle>(Shape);      // 取出具体对象, 不符抛异常
//

#include <cassert>
#include <cstddef>
#include <cstring>
#include <functional>
#include <memory>
#include <new>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <typeinfo>
#include <utility>

#include <foundation/common.hpp>
#include <foundation/exception.hpp>
#include <foundation/type.hpp>

#include <foundation/memory/facade/heap.hpp>

namespace pebble::foundation {

// ============================================================================
// 前向声明
// ============================================================================
template <typename Interface>
class ploy;

template <typename Ty, typename Interface>
Ty* ployCastPtr(ploy<Interface>& Poly);

template <typename Ty, typename Interface>
Ty const* ployCastPtr(ploy<Interface> const& Poly);

template <typename Ty, typename Interface>
Ty& ployCast(ploy<Interface>& Poly);

template <typename Ty, typename Interface>
Ty const& ployCast(ploy<Interface> const& Poly);

template <typename Interface>
bool ployEmpty(ploy<Interface> const& Poly) noexcept;

template <typename Interface>
std::type_info const& ployType(ploy<Interface> const& Poly) noexcept;

// ============================================================================
// 异常类型 (经引擎异常系统 raise 抛出)
// ============================================================================
/**
 * @brief 空 ploy 成员访问 / 转换时抛出的异常 (对齐 folly::BadPolyAccess)
 * @note 消息经 raise 注入 what(); 无异常构建下经 GErrorObserver 记录后 abort.
 */
class bad_ploy_access : public std::logic_error {
public:
    using std::logic_error::logic_error;
};

/**
 * @brief ployCast 类型不匹配时抛出的异常 (对齐 folly::BadPolyCast)
 * @note 继承 std::bad_cast, 与标准一致无法携带消息; 描述经 GErrorObserver 记录.
 */
class bad_ploy_cast : public std::bad_cast {};

// ============================================================================
// 接口定义工具
// ============================================================================
/**
 * @brief 成员绑定列表: 接口 Members 别名的返回类型
 * @note 元素为成员函数指针或自由函数指针(自由函数首形参为隐式 this).
 *       重载成员经 PloySig<签名>(&Ty::member) 消歧.
 */
template <auto... Members>
struct ploy_members {};

/**
 * @brief 接口继承声明基类: struct IFooBar : ploy_extends<IFoo> { ... };
 * @tparam Interfaces 被扩展的接口(可为多个)
 * @note 同时提供默认 Interface(透传 Base 的构造)与空 Members, 因此仅聚合
 *       父接口而不新增成员的接口无需再写任何东西; subsumptions 供 ploy
 *       计算父接口列表(ploy<IFooBar> 可隐式转换为 ploy<IFoo>).
 */
template <typename... Interfaces>
struct ploy_extends : virtual Interfaces... {
    using subsumptions = std::tuple<Interfaces...>;

    template <typename Base>
    struct Interface : Base {
        Interface() = default;
        using Base::Base;
    };

    template <typename Ty>
    using Members = ploy_members<>;
};

/**
 * @brief 成员指针签名消歧工具
 * @tparam Signature 目标签名, 如 i32() const / void(i32)
 * @note 用法: ploy_members<PloySig<i32() const>(&Ty::value),
 *             PloySig<void(i32)>(&Ty::value)>;
 *       const 签名与非 const 签名互相放宽(对齐 folly::sig).
 */
template <typename Signature>
struct ploy_sig;

template <typename Ret, typename... Args>
struct ploy_sig<Ret(Args...)> {
    template <typename Class>
    constexpr auto operator()(Ret (Class::*Member)(Args...)) const noexcept -> Ret (Class::*)(Args...) {
        return Member;
    }

    template <typename Class>
    constexpr auto operator()(Ret (Class::*Member)(Args...) const) const noexcept -> Ret (Class::*)(Args...) const {
        return Member;
    }

    constexpr auto operator()(Ret (*Function)(Args...)) const noexcept -> Ret (*)(Args...) {
        return Function;
    }
};

template <typename Ret, typename... Args>
struct ploy_sig<Ret(Args...) const> {
    template <typename Class>
    constexpr auto operator()(Ret (Class::*Member)(Args...) const) const noexcept -> Ret (Class::*)(Args...) const {
        return Member;
    }

    template <typename Class>
    constexpr auto operator()(Ret (Class::*Member)(Args...)) const noexcept -> Ret (Class::*)(Args...) {
        return Member;
    }
};

template <typename Signature>
inline constexpr ploy_sig<Signature> PloySig{};

/**
 * @brief 接口定义内引用"当前 ploy 实例类型"的别名
 * @tparam Base 接口模板形参 (Interface 的 Base)
 * @note 用法: void consume(ploy_self<Base> const& Other) { ployCall<0>(*this, Other); }
 *       在 ploy<Interface> 中等价于 ploy<Interface>, 在签名推导替身
 *       archetype 中等价于 archetype<Interface> (运行期自动替换为 ploy).
 *       形参建议使用 const&, 配合多接口分发时经 ployCast 运行时校验类型.
 */
template <typename Base>
using ploy_self = typename std::remove_cvref_t<Base>::ploy_self_type;

/**
 * @brief Ty 满足接口 Interface 的约束
 * @tparam Ty 具体类型
 * @tparam Interface 接口(提供 Interface 模板与 Members 别名)
 * @note 检查 Members<Ty> 可实例化(绑定成员存在); 更深的签名兼容
 *       在 vtable 实例化时(首次存入该类型)报错.
 */
template <typename Ty, typename Interface>
concept ploy_interface = requires {
    typename Interface::template Members<Ty>;
};

// ============================================================================
// 内部实现
// ============================================================================
namespace utilities {

// ---------------------------------------------------------------------------
// 编译期类型列表 (子接口折叠用)
// ---------------------------------------------------------------------------
template <typename... Interfaces>
struct ploy_type_list {};

template <typename List, typename Item>
struct type_list_push_front_impl;
template <typename... Items, typename Item>
struct type_list_push_front_impl<ploy_type_list<Items...>, Item> {
    using type = ploy_type_list<Item, Items...>;
};
template <typename List, typename Item>
using type_list_push_front = typename type_list_push_front_impl<List, Item>::type;

template <typename List, typename Item>
struct type_list_push_back_impl;
template <typename... Items, typename Item>
struct type_list_push_back_impl<ploy_type_list<Items...>, Item> {
    using type = ploy_type_list<Items..., Item>;
};
template <typename List, typename Item>
using type_list_push_back = typename type_list_push_back_impl<List, Item>::type;

template <typename ListOfLists>
struct type_list_join;
template <>
struct type_list_join<ploy_type_list<>> {
    using type = ploy_type_list<>;
};
template <typename... Items>
struct type_list_join<ploy_type_list<ploy_type_list<Items...>>> {
    using type = ploy_type_list<Items...>;
};
template <typename... A, typename... B, typename... Rest>
struct type_list_join<ploy_type_list<ploy_type_list<A...>, ploy_type_list<B...>, Rest...>> {
    using type = typename type_list_join<ploy_type_list<ploy_type_list<A..., B...>, Rest...>>::type;
};

template <template <typename> class F, typename List>
struct type_list_transform;
template <template <typename> class F, typename... Items>
struct type_list_transform<F, ploy_type_list<Items...>> {
    using type = ploy_type_list<typename F<Items>::type...>;
};

template <typename List, typename Item>
struct type_list_contains;
template <typename... Items, typename Item>
struct type_list_contains<ploy_type_list<Items...>, Item>
    : std::bool_constant<(std::is_same_v<Items, Item> || ...)> {};

template <typename List>
struct type_list_reverse;
template <>
struct type_list_reverse<ploy_type_list<>> {
    using type = ploy_type_list<>;
};
template <typename Head, typename... Tail>
struct type_list_reverse<ploy_type_list<Head, Tail...>> {
    using type = type_list_push_back<typename type_list_reverse<ploy_type_list<Tail...>>::type, Head>;
};

template <typename List, typename Result>
struct type_list_unique;
template <typename Result>
struct type_list_unique<ploy_type_list<>, Result> {
    using type = Result;
};
template <typename Head, typename... Tail, typename Result>
struct type_list_unique<ploy_type_list<Head, Tail...>, Result> {
    using type = std::conditional_t<
        type_list_contains<Result, Head>::value,
        typename type_list_unique<ploy_type_list<Tail...>, Result>::type,
        typename type_list_unique<ploy_type_list<Tail...>, type_list_push_back<Result, Head>>::type>;
};

// ---------------------------------------------------------------------------
// 子接口列表: 折叠 I 经 ploy_extends 声明的(递归)父接口
// ---------------------------------------------------------------------------
template <typename Tuple>
struct subsumptions_from_tuple;
template <typename... Interfaces>
struct subsumptions_from_tuple<std::tuple<Interfaces...>> {
    using type = ploy_type_list<Interfaces...>;
};

template <typename Interface, typename = void>
struct subsumptions_of_impl {
    using type = ploy_type_list<>;
};

template <typename Interface>
struct inclusive_subsumptions_of {
    using type = type_list_push_front<typename subsumptions_of_impl<Interface>::type, Interface>;
};

template <typename Interface>
struct subsumptions_of_impl<Interface, std::void_t<typename Interface::subsumptions>> {
    using Direct = typename subsumptions_from_tuple<typename Interface::subsumptions>::type;
    using type = typename type_list_join<
        typename type_list_transform<inclusive_subsumptions_of, Direct>::type>::type;
};

// 结果: 父接口在前, 顶层接口不在内; 反向去重保证稳定的选择序
template <typename Interface>
using subsumptions_of =
    typename type_list_reverse<typename type_list_unique<
        typename type_list_reverse<typename subsumptions_of_impl<Interface>::type>::type,
        ploy_type_list<>>::type>::type;

// 接口模板实例化: Interface::Interface<Node>
template <typename Interface, typename Node>
using interface_of = typename Interface::template Interface<Node>;

// ---------------------------------------------------------------------------
// 存储区: 16 字节 SBO, 与堆指针共用同一块字节 (不使用 union, 规避活跃成员规则)
// ---------------------------------------------------------------------------
inline constexpr usize PloySboSize = sizeof(f64[2]);
inline constexpr usize PloySboAlign = alignof(f64[2]);

/**
 * @brief 是否可原地存储 (SBO)
 * @tparam Ty 存储类型
 * @note 非引用、不超过 16 字节、对齐不超过 8 且 nothrow 移动构造;
 *       对齐检查是对 folly::Poly 的修正(避免过对齐类型内嵌时的 UB).
 */
template <typename Ty>
inline constexpr bool IsInSituStorage =
    !std::is_reference_v<Ty> &&
    sizeof(Ty) <= PloySboSize &&
    alignof(Ty) <= PloySboAlign &&
    std::is_nothrow_move_constructible_v<Ty>;

/**
 * @brief ploy 的数据区
 * @note 拷贝/赋值构造是 no-op: 其中对象的生命周期完全由 vtable 管理,
 *       逐字节拷贝会双重持有; 交换请走 swapData.
 */
struct ploy_data {
    alignas(PloySboAlign) std::byte Bytes[PloySboSize]{};

    ploy_data() = default;
    ploy_data(ploy_data const&) {}
    ploy_data& operator=(ploy_data const&) { return *this; }
};

[[nodiscard]] inline void* doLoadHeapPointer(ploy_data const& Data) noexcept {
    void* Pointer = nullptr;
    std::memcpy(&Pointer, Data.Bytes, sizeof(void*));
    return Pointer;
}

inline void doStoreHeapPointer(ploy_data& Data, void* Pointer) noexcept {
    std::memcpy(Data.Bytes, &Pointer, sizeof(void*));
}

/**
 * @brief 交换两个数据区 (整块字节交换, 对原地/堆两种状态都正确)
 */
inline void swapData(ploy_data& Lhs, ploy_data& Rhs) noexcept {
    ploy_data Temporary{};
    std::memcpy(Temporary.Bytes, Lhs.Bytes, PloySboSize);
    std::memcpy(Lhs.Bytes, Rhs.Bytes, PloySboSize);
    std::memcpy(Rhs.Bytes, Temporary.Bytes, PloySboSize);
}

/**
 * @brief 取存储对象的指针 (O(1))
 * @tparam Ty 存储类型
 * @param Data 数据区
 * @return 原地路径经 std::launder 清洗; 堆路径取存储的指针
 */
template <typename Ty>
[[nodiscard]] Ty* getObjectPtr(ploy_data& Data) noexcept {
    if constexpr (IsInSituStorage<Ty>) {
        return std::launder(reinterpret_cast<Ty*>(Data.Bytes));
    } else {
        return static_cast<Ty*>(doLoadHeapPointer(Data));
    }
}

template <typename Ty>
[[nodiscard]] Ty const* getObjectPtr(ploy_data const& Data) noexcept {
    if constexpr (IsInSituStorage<Ty>) {
        return std::launder(reinterpret_cast<Ty const*>(Data.Bytes));
    } else {
        return static_cast<Ty const*>(doLoadHeapPointer(Data));
    }
}

// ploy 继承链标记: 用于把 ploy(及其基类链)与其他类型区分开,
// 防止模板构造劫持拷贝构造/转换构造
struct ploy_base_tag {};

template <typename Ty>
inline constexpr bool IsPloy = std::is_base_of_v<ploy_base_tag, std::remove_cvref_t<Ty>>;

/// 纯类型标记: 供 vtable 构造函数携带具体存储类型
template <typename Ty>
struct type_tag {};

// ---------------------------------------------------------------------------
// 签名推导替身 (archetype): 仅取成员指针推导签名, 从不实例化函数体
// ---------------------------------------------------------------------------
/**
 * @brief 万能返回占位: 可转换到任意类型(实现为 terminate, 永不执行)
 * @note 使 archetype 的接口方法体 "return ployCall<K>(*this);" 可以编译,
 *       以获得与 ploy 完全一致的成员签名.
 */
struct bottom {
    template <typename Ty>
    [[noreturn]] operator Ty&&() const {
        std::terminate();
    }
};

/**
 * @brief archetype 的公共基: 提供分发桩与常用运算符声明
 * @note 运算符仅声明不定义, 供 decltype 绑定的签名推导
 *       (如 +[](Ty const& L, Ty const& R) -> decltype(L + R)); 返回 bottom
 *       的绑定在擦除签名中替换为 ploy<Interface>.
 */
struct archetype_base : bottom {
    archetype_base() = default;
    template <typename Ty>
    archetype_base(Ty&&) {}

    template <size_t K, typename... Args>
    [[noreturn]] bottom doPloyCall(Args&&...) const {
        std::terminate();
    }

    friend bottom operator==(archetype_base const&, archetype_base const&);
    friend bottom operator!=(archetype_base const&, archetype_base const&);
    friend bottom operator<(archetype_base const&, archetype_base const&);
    friend bottom operator<=(archetype_base const&, archetype_base const&);
    friend bottom operator>(archetype_base const&, archetype_base const&);
    friend bottom operator>=(archetype_base const&, archetype_base const&);
    friend bottom operator+(archetype_base const&, archetype_base const&);
    friend bottom operator+=(archetype_base const&, archetype_base const&);
    friend bottom operator-(archetype_base const&, archetype_base const&);
    friend bottom operator-=(archetype_base const&, archetype_base const&);
    friend bottom operator*(archetype_base const&, archetype_base const&);
    friend bottom operator*=(archetype_base const&, archetype_base const&);
    friend bottom operator/(archetype_base const&, archetype_base const&);
    friend bottom operator/=(archetype_base const&, archetype_base const&);
    friend bottom operator%(archetype_base const&, archetype_base const&);
    friend bottom operator%=(archetype_base const&, archetype_base const&);
    friend bottom operator<<(archetype_base const&, archetype_base const&);
    friend bottom operator<<=(archetype_base const&, archetype_base const&);
    friend bottom operator>>(archetype_base const&, archetype_base const&);
    friend bottom operator>>=(archetype_base const&, archetype_base const&);
};

template <typename Interface>
struct archetype_holder;

template <typename Interface>
struct archetype_root : archetype_base {
    using ploy_self_type = typename archetype_holder<Interface>::type;
    using interface_type = Interface;
};

template <typename Top, typename... Subs>
struct archetype_sub_fold;
template <typename Top>
struct archetype_sub_fold<Top> {
    using type = archetype_root<Top>;
};
template <typename Top, typename Sub, typename... Rest>
struct archetype_sub_fold<Top, Sub, Rest...> {
    using type = interface_of<Sub, typename archetype_sub_fold<Top, Rest...>::type>;
};

template <typename Interface, typename subsumptions>
struct archetype_of_impl;
template <typename Interface, typename... Subs>
struct archetype_of_impl<Interface, ploy_type_list<Subs...>> {
    using type = interface_of<Interface, typename archetype_sub_fold<Interface, Subs...>::type>;
};

template <typename Interface>
struct archetype_holder {
    using type = typename archetype_of_impl<Interface, subsumptions_of<Interface>>::type;
};

// 签名推导替身: 与 ploy<Interface> 同形状(含全部父接口成员)的纯类型
template <typename Interface>
using archetype = typename archetype_holder<Interface>::type;

// ---------------------------------------------------------------------------
// 绑定列表与擦除签名
// ---------------------------------------------------------------------------
/// 具体类型 Ty 的成员绑定列表 (I::template Members<Ty>)
template <typename Interface, typename Ty>
using bound_members_of = typename Interface::template Members<Ty>;

/// 接口的擦除槽签名来源 (I::template Members<archetype<Interface>>)
template <typename Interface>
using archetype_members_of = typename Interface::template Members<archetype<Interface>>;

/**
 * @brief 擦除形参: 接口方法中出现的 archetype (即 ploy_self 形参) 替换为 ploy
 * @note 形参统一映射为 ploy<Interface> const&, 多接口分发时经 ployCast 解包.
 */
template <typename Arg, typename Interface>
using erased_arg_t = std::conditional_t<
    std::is_same_v<std::remove_cvref_t<Arg>, archetype<Interface>>,
    ploy<Interface> const&,
    Arg>;

/**
 * @brief 擦除返回: archetype 或 bottom 的返回替换为 ploy<Interface>
 * @note decltype 风格的自由函数绑定 (如 -> decltype(L + R)) 在替身上推导出
 *       archetype/bottom, 运行期实际为具体类型; 统一替换为 ploy 后经隐式
 *       构造转回, 使多接口分发可用值语义完成.
 */
template <typename Ret, typename Interface>
using erased_ret_t = std::conditional_t<
    std::is_same_v<std::remove_cvref_t<Ret>, archetype<Interface>> ||
        std::is_same_v<std::remove_cvref_t<Ret>, bottom>,
    ploy<Interface>,
    Ret>;

/**
 * @brief 从绑定成员指针推导擦除后的函数指针签名
 * @tparam Member 替身 (archetype) 的成员指针或自由函数指针
 * @tparam Interface 顶层接口
 * @note 成员指针: R (C::*)(Args...)        -> R(*)(ploy_data&, Args...)
 *                R (C::*)(Args...) const   -> R(*)(ploy_data const&, Args...)
 *       自由函数: R(*)(This&, Args...)     -> R(*)(ploy_data&, Args...)
 *                R(*)(This const&, Args...) -> R(*)(ploy_data const&, Args...)
 *       均含 noexcept 变体.
 */
template <typename Member, typename Interface>
struct erased_slot;

template <typename Ret, typename Class, typename... Args, typename Interface>
struct erased_slot<Ret (Class::*)(Args...), Interface> {
    using type = erased_ret_t<Ret, Interface> (*)(ploy_data&, erased_arg_t<Args, Interface>...);
};

template <typename Ret, typename Class, typename... Args, typename Interface>
struct erased_slot<Ret (Class::*)(Args...) const, Interface> {
    using type = erased_ret_t<Ret, Interface> (*)(ploy_data const&, erased_arg_t<Args, Interface>...);
};

template <typename Ret, typename Class, typename... Args, typename Interface>
struct erased_slot<Ret (Class::*)(Args...) noexcept, Interface> {
    using type = erased_ret_t<Ret, Interface> (*)(ploy_data&, erased_arg_t<Args, Interface>...) noexcept;
};

template <typename Ret, typename Class, typename... Args, typename Interface>
struct erased_slot<Ret (Class::*)(Args...) const noexcept, Interface> {
    using type = erased_ret_t<Ret, Interface> (*)(ploy_data const&, erased_arg_t<Args, Interface>...) noexcept;
};

template <typename Ret, typename This, typename... Args, typename Interface>
struct erased_slot<Ret (*)(This&, Args...), Interface> {
    using type = erased_ret_t<Ret, Interface> (*)(ploy_data&, erased_arg_t<Args, Interface>...);
};

template <typename Ret, typename This, typename... Args, typename Interface>
struct erased_slot<Ret (*)(This const&, Args...), Interface> {
    using type = erased_ret_t<Ret, Interface> (*)(ploy_data const&, erased_arg_t<Args, Interface>...);
};

template <typename Ret, typename This, typename... Args, typename Interface>
struct erased_slot<Ret (*)(This&, Args...) noexcept, Interface> {
    using type = erased_ret_t<Ret, Interface> (*)(ploy_data&, erased_arg_t<Args, Interface>...) noexcept;
};

template <typename Ret, typename This, typename... Args, typename Interface>
struct erased_slot<Ret (*)(This const&, Args...) noexcept, Interface> {
    using type = erased_ret_t<Ret, Interface> (*)(ploy_data const&, erased_arg_t<Args, Interface>...) noexcept;
};

template <typename Member, typename Interface>
using erased_slot_t = typename erased_slot<Member, Interface>::type;

/**
 * @brief 绑定的形参列表 (用于 slot 形参 -> 具体形参的适配)
 * @tparam Member 绑定类型 (成员指针或自由函数指针)
 * @note 成员指针取全部形参; 自由函数丢弃首个(隐式 this)形参.
 *       主模板以类型为参数, 避免 MSVC 对 "auto 非类型主模板 + 类型
 *       偏特化" 的组合解析失败.
 */
template <typename Member>
struct binding_parameter_list;

template <typename Ret, typename Class, typename... Args>
struct binding_parameter_list<Ret (Class::*)(Args...)> {
    using type = std::tuple<Args...>;
};

template <typename Ret, typename Class, typename... Args>
struct binding_parameter_list<Ret (Class::*)(Args...) const> {
    using type = std::tuple<Args...>;
};

template <typename Ret, typename Class, typename... Args>
struct binding_parameter_list<Ret (Class::*)(Args...) noexcept> {
    using type = std::tuple<Args...>;
};

template <typename Ret, typename Class, typename... Args>
struct binding_parameter_list<Ret (Class::*)(Args...) const noexcept> {
    using type = std::tuple<Args...>;
};

template <typename... Args>
struct free_function_parameters;
template <typename First, typename... Rest>
struct free_function_parameters<First, Rest...> {
    using type = std::tuple<Rest...>;
};
template <>
struct free_function_parameters<> {
    using type = std::tuple<>;
};

template <typename Ret, typename... Args>
struct binding_parameter_list<Ret (*)(Args...)> {
    using type = typename free_function_parameters<Args...>::type;
};

template <auto Member>
using binding_parameters_of_t = typename binding_parameter_list<decltype(Member)>::type;

// ---------------------------------------------------------------------------
// slot 形参适配与 thunk 生成
// ---------------------------------------------------------------------------
/**
 * @brief slot 形参 -> 具体绑定形参的适配
 * @tparam BoundArg 具体绑定的形参类型
 * @param Value slot 实参
 * @return 若 slot 形参是 ploy 且不能直接传给绑定(多接口分发), 经 ployCast
 *         运行时校验并解包为存储类型的引用; 否则原样转发
 */
template <typename BoundArg, typename SlotArg>
decltype(auto) castArg(SlotArg&& Value) {
    using Decayed = std::remove_cvref_t<SlotArg>;
    if constexpr (IsPloy<Decayed> && !std::is_convertible_v<SlotArg&&, BoundArg>) {
        return ployCast<std::remove_cvref_t<BoundArg>>(Value);
    } else {
        return std::forward<SlotArg>(Value);
    }
}

/**
 * @brief 把具体绑定包装成擦除后的函数指针 (vtable 槽)
 * @tparam Ty 存储类型
 * @tparam Member 具体绑定 (成员指针或自由函数指针)
 * @tparam Slot 擦除槽的函数指针类型 (由替身签名推导)
 */
template <typename Ty, auto Member, typename Slot>
struct thunk_factory;

template <typename Ty, auto Member, typename Ret, typename... SlotArgs>
struct thunk_factory<Ty, Member, Ret (*)(ploy_data&, SlotArgs...)> {
    static Ret call(ploy_data& Data, SlotArgs... Args) {
        return invokeBound(Data, std::index_sequence_for<SlotArgs...>{},
                           static_cast<SlotArgs&&>(Args)...);
    }
    static constexpr auto Value = &call;

private:
    template <size_t... Is>
    static Ret invokeBound(ploy_data& Data, std::index_sequence<Is...>, SlotArgs... Args) {
        return std::invoke(Member, *getObjectPtr<Ty>(Data),
                           castArg<std::tuple_element_t<Is, binding_parameters_of_t<Member>>>(
                               std::forward<SlotArgs>(Args))...);
    }
};

template <typename Ty, auto Member, typename Ret, typename... SlotArgs>
struct thunk_factory<Ty, Member, Ret (*)(ploy_data const&, SlotArgs...)> {
    static Ret call(ploy_data const& Data, SlotArgs... Args) {
        return invokeBound(Data, std::index_sequence_for<SlotArgs...>{},
                           static_cast<SlotArgs&&>(Args)...);
    }
    static constexpr auto Value = &call;

private:
    template <size_t... Is>
    static Ret invokeBound(ploy_data const& Data, std::index_sequence<Is...>, SlotArgs... Args) {
        return std::invoke(Member, *getObjectPtr<Ty>(Data),
                           castArg<std::tuple_element_t<Is, binding_parameters_of_t<Member>>>(
                               std::forward<SlotArgs>(Args))...);
    }
};

template <typename Ty, auto Member, typename Ret, typename... SlotArgs>
struct thunk_factory<Ty, Member, Ret (*)(ploy_data&, SlotArgs...) noexcept> {
    static Ret call(ploy_data& Data, SlotArgs... Args) noexcept {
        return invokeBound(Data, std::index_sequence_for<SlotArgs...>{},
                           static_cast<SlotArgs&&>(Args)...);
    }
    static constexpr auto Value = &call;

private:
    template <size_t... Is>
    static Ret invokeBound(ploy_data& Data, std::index_sequence<Is...>, SlotArgs... Args) noexcept {
        return std::invoke(Member, *getObjectPtr<Ty>(Data),
                           castArg<std::tuple_element_t<Is, binding_parameters_of_t<Member>>>(
                               std::forward<SlotArgs>(Args))...);
    }
};

template <typename Ty, auto Member, typename Ret, typename... SlotArgs>
struct thunk_factory<Ty, Member, Ret (*)(ploy_data const&, SlotArgs...) noexcept> {
    static Ret call(ploy_data const& Data, SlotArgs... Args) noexcept {
        return invokeBound(Data, std::index_sequence_for<SlotArgs...>{},
                           static_cast<SlotArgs&&>(Args)...);
    }
    static constexpr auto Value = &call;

private:
    template <size_t... Is>
    static Ret invokeBound(ploy_data const& Data, std::index_sequence<Is...>, SlotArgs... Args) noexcept {
        return std::invoke(Member, *getObjectPtr<Ty>(Data),
                           castArg<std::tuple_element_t<Is, binding_parameters_of_t<Member>>>(
                               std::forward<SlotArgs>(Args))...);
    }
};

/**
 * @brief 生成第 K 个槽的 thunk: 以具体绑定包装成擦除后的函数指针
 * @tparam Ty 存储类型
 * @tparam Member 具体绑定 (成员指针或自由函数指针)
 * @tparam ArcheMember 替身绑定类型 (决定擦除槽的函数指针签名)
 * @tparam Interface 接口
 * @note ArcheMember 以类型参数传递: MSVC 不支持 decltype(auto 非类型
 *       模板参数) 作为另一个 auto 非类型模板实参.
 */
template <typename Ty, auto Member, typename ArcheMember, typename Interface>
constexpr auto makeThunk() noexcept {
    using Slot = erased_slot_t<ArcheMember, Interface>;
    return thunk_factory<Ty, Member, Slot>::Value;
}

// ---------------------------------------------------------------------------
// 特殊操作 (vtable 的固定槽)
// ---------------------------------------------------------------------------
/**
 * @brief 销毁存储对象 (原地析构; 堆路径析构后经引擎堆归还内存)
 */
template <typename Ty>
void doDestroy(ploy_data& Data) noexcept {
    if constexpr (IsInSituStorage<Ty>) {
        std::destroy_at(getObjectPtr<Ty>(Data));
    } else {
        std::destroy_at(getObjectPtr<Ty>(Data));
        memory::heap::instance().deallocate(doLoadHeapPointer(Data), sizeof(Ty), alignof(Ty));
    }
}

/**
 * @brief 拷贝构造到目标数据区 (堆路径经引擎堆分配, 构造抛异常时归还)
 * @note 不可拷贝类型该操作永远不可达 (非拷贝接口禁止拷贝 ploy, 可拷贝
 *       接口禁止存入不可拷贝类型), 但 vtable 需要一个可编译的函数指针,
 *       故触发时经引擎异常系统报告契约错误.
 */
template <typename Ty>
void doCopyTo(ploy_data& Dst, ploy_data const& Src) {
    if constexpr (!std::is_copy_constructible_v<Ty>) {
        raise<bad_ploy_access>("ploy: 存储类型不可拷贝, 拷贝操作不可用");
    } else if constexpr (IsInSituStorage<Ty>) {
        std::construct_at(getObjectPtr<Ty>(Dst), *getObjectPtr<Ty>(Src));
    } else {
        void* const Raw = memory::heap::instance().allocate(
            sizeof(Ty), alignof(Ty),
            memory::alloc_hints{.Lifetime = memory::ELifetime::Persistent});
        try {
            std::construct_at(static_cast<Ty*>(Raw), *getObjectPtr<Ty>(Src));
        } catch (...) {
            memory::heap::instance().deallocate(Raw, sizeof(Ty), alignof(Ty));
            throw;
        }
        doStoreHeapPointer(Dst, Raw);
    }
}

/**
 * @brief 移动构造到目标数据区, 源置为已移动状态
 * @note 原地路径移动后析构源; 堆路径直接交换指针, 源留空
 */
template <typename Ty>
void doMoveTo(ploy_data& Dst, ploy_data& Src) noexcept {
    if constexpr (IsInSituStorage<Ty>) {
        std::construct_at(getObjectPtr<Ty>(Dst), std::move(*getObjectPtr<Ty>(Src)));
        std::destroy_at(getObjectPtr<Ty>(Src));
    } else {
        doStoreHeapPointer(Dst, doLoadHeapPointer(Src));
        doStoreHeapPointer(Src, nullptr);
    }
}

template <typename Ty>
std::type_info const& getTypeInfo() noexcept {
    return typeid(Ty);
}

template <typename Ty>
void* getAddress(ploy_data& Data) noexcept {
    return getObjectPtr<Ty>(Data);
}

template <typename Ty>
void const* getConstAddress(ploy_data const& Data) noexcept {
    return getObjectPtr<Ty>(Data);
}

// ---------------------------------------------------------------------------
// vtable
// ---------------------------------------------------------------------------
template <typename Interface,
          typename Members = archetype_members_of<Interface>,
          typename subsumptions = subsumptions_of<Interface>>
struct ploy_vtable;

template <typename Interface, typename Ty>
[[nodiscard]] ploy_vtable<Interface> const& getVtableFor() noexcept;

/**
 * @brief 子接口的 vtable 指针 (接口继承时, 父接口部分经它访问)
 */
template <typename Interface>
struct ploy_sub_vtable {
    ploy_vtable<Interface> const* Pointer;
};

/**
 * @brief 接口 I 的 vtable: 特殊操作 + 按 Members 顺序的擦除成员槽
 * @tparam Interface 接口
 * @tparam Members 替身签名列表 (默认取 archetype 的绑定)
 * @tparam subsumptions 父接口列表 (每个父接口一个 ploy_sub_vtable 基类)
 * @note vtable 类型只依赖接口与存储类型, 不依赖存储值; 每个
 *       (Interface, Ty) 对一份静态实例.
 */
template <typename Interface, auto... ArcheMembers, typename... subsumptions>
struct ploy_vtable<Interface, ploy_members<ArcheMembers...>, ploy_type_list<subsumptions...>>
    : ploy_sub_vtable<subsumptions>... {
    void (*Destroy)(ploy_data&) noexcept;
    void (*CopyTo)(ploy_data&, ploy_data const&);
    void (*MoveTo)(ploy_data&, ploy_data&) noexcept;
    std::type_info const& (*TypeInfo)() noexcept;
    void* (*Address)(ploy_data&) noexcept;
    void const* (*ConstAddress)(ploy_data const&) noexcept;

    std::tuple<erased_slot_t<decltype(ArcheMembers), Interface>...> Members;

    /**
     * @brief 以具体类型 Ty 实例化 vtable
     * @tparam Ty 存储类型
     * @tparam Members Ty 的绑定列表 (与 ArcheMembers 逐位对应)
     */
    template <typename Ty, auto... Members>
    explicit ploy_vtable(type_tag<Ty>, ploy_members<Members...>) noexcept
        : ploy_sub_vtable<subsumptions>{&getVtableFor<subsumptions, Ty>()}...,
          Destroy(&doDestroy<Ty>),
          CopyTo(&doCopyTo<Ty>),
          MoveTo(&doMoveTo<Ty>),
          TypeInfo(&getTypeInfo<Ty>),
          Address(&getAddress<Ty>),
          ConstAddress(&getConstAddress<Ty>),
          Members{makeThunk<Ty, Members, decltype(ArcheMembers), Interface>()...} {}
};

/**
 * @brief 取 (Interface, Ty) 对的 vtable 静态实例
 */
template <typename Interface, typename Ty>
[[nodiscard]] ploy_vtable<Interface> const& getVtableFor() noexcept {
    static ploy_vtable<Interface> const Vtable{type_tag<Ty>{}, bound_members_of<Interface, Ty>{}};
    return Vtable;
}

/**
 * @brief 从顶层 vtable 选出子接口 I 的部分
 * @note 顶层接口自身: 精确匹配; 父接口: 经 ploy_sub_vtable 基类转换.
 */
template <typename Interface>
[[nodiscard]] ploy_vtable<Interface> const& selectSubVtable(ploy_vtable<Interface> const& Vtable) noexcept {
    return Vtable;
}

template <typename Interface>
[[nodiscard]] ploy_vtable<Interface> const& selectSubVtable(ploy_sub_vtable<Interface> const& Sub) noexcept {
    return *Sub.Pointer;
}

// ---------------------------------------------------------------------------
// 根、节点与访问器
// ---------------------------------------------------------------------------
/**
 * @brief ploy 的存储根: 数据区 + 顶层接口的 vtable 指针
 * @note vtable 指针为空 <=> ploy 为空; 成员私有, 仅经 ploy_access 与
 *       ploy 自身访问.
 */
template <typename Interface>
struct ploy_root : ploy_base_tag {
    using ploy_self_type = ploy<Interface>;
    using interface_type = Interface;

    ploy_root() = default;

private:
    friend struct ploy_access;
    template <typename OtherInterface>
    friend class ploy;

    ploy_data Data{};
    ploy_vtable<Interface> const* Vtable = nullptr;
};

/**
 * @brief 内部访问器: 根访问、成员分发 (ploy 与节点间唯一的通道)
 * @note 必须先于 ploy_node 定义: 节点的分发调用带显式模板实参,
 *       访问器不完整时 MSVC 无法解析 "callMember<K, Interface>".
 */
struct ploy_access {
    template <typename Interface>
    static ploy_root<Interface>& getRoot(ploy_root<Interface>& Root) noexcept { return Root; }

    template <typename Interface>
    static ploy_root<Interface> const& getRoot(ploy_root<Interface> const& Root) noexcept { return Root; }

    template <typename Interface>
    static ploy_data& getData(ploy_root<Interface>& Root) noexcept { return Root.Data; }

    template <typename Interface>
    static ploy_data const& getData(ploy_root<Interface> const& Root) noexcept { return Root.Data; }

    template <typename Interface>
    static ploy_vtable<Interface> const* getVtablePtr(ploy_root<Interface> const& Root) noexcept { return Root.Vtable; }

    /**
     * @brief 成员分发: 选出本接口的子 vtable, 调第 K 个槽
     * @tparam K 绑定序号
     * @tparam Interface 发起调用的接口 (决定子 vtable)
     * @tparam Top 顶层接口 (经根指针推导)
     * @note 空 ploy 经引擎异常系统抛 bad_ploy_access.
     */
    template <size_t K, typename Interface, typename Top, typename... Args>
    static decltype(auto) callMember(ploy_root<Top>& Root, Args&&... Values) {
        if (Root.Vtable == nullptr) [[unlikely]] {
            raise<bad_ploy_access>("ployCall: 空 ploy 的成员调用");
        }
        return std::get<K>(selectSubVtable<Interface>(*Root.Vtable).Members)(
            Root.Data, std::forward<Args>(Values)...);
    }

    template <size_t K, typename Interface, typename Top, typename... Args>
    static decltype(auto) callMember(ploy_root<Top> const& Root, Args&&... Values) {
        if (Root.Vtable == nullptr) [[unlikely]] {
            raise<bad_ploy_access>("ployCall: 空 ploy 的成员调用");
        }
        return std::get<K>(selectSubVtable<Interface>(*Root.Vtable).Members)(
            Root.Data, std::forward<Args>(Values)...);
    }
};

/**
 * @brief 接口链节点: 提供 ployCall 的分发钩子
 * @tparam Interface 本层接口 (决定选哪张子 vtable)
 * @tparam Tail 内层链 (最终到达 ploy_root<顶层接口>)
 */
template <typename Interface, typename Tail>
struct ploy_node : Tail {
    using Tail::Tail;

    template <size_t K, typename... Args>
    decltype(auto) doPloyCall(Args&&... Values) {
        return ploy_access::callMember<K, Interface>(*this, std::forward<Args>(Values)...);
    }

    template <size_t K, typename... Args>
    decltype(auto) doPloyCall(Args&&... Values) const {
        return ploy_access::callMember<K, Interface>(*this, std::forward<Args>(Values)...);
    }
};

// ---------------------------------------------------------------------------
// ploy 的基类折叠: Interface::Interface<ploy_node<...>> 层层包裹, 根为顶层 root
// ---------------------------------------------------------------------------
template <typename Top, typename... Subs>
struct ploy_sub_fold;
template <typename Top>
struct ploy_sub_fold<Top> {
    using type = ploy_root<Top>;
};
template <typename Top, typename Sub, typename... Rest>
struct ploy_sub_fold<Top, Sub, Rest...> {
    using type = interface_of<Sub, ploy_node<Sub, typename ploy_sub_fold<Top, Rest...>::type>>;
};

template <typename Interface, typename subsumptions>
struct ploy_base_fold_impl;
template <typename Interface, typename... Subs>
struct ploy_base_fold_impl<Interface, ploy_type_list<Subs...>> {
    using type = interface_of<Interface, ploy_node<Interface, typename ploy_sub_fold<Interface, Subs...>::type>>;
};

/// ploy<Interface> 的基类: 顶层接口的 Interface 在最外层, 根在最内层
template <typename Interface>
using ploy_base = typename ploy_base_fold_impl<Interface, subsumptions_of<Interface>>::type;

} // namespace pebble::foundation::utilities

// ============================================================================
// ploy<Interface>: 值语义类型擦除容器
// ============================================================================
/**
 * @brief 值语义的类型擦除容器 (架构对齐 folly::Poly)
 * @tparam Interface 接口: 提供嵌套 Interface 模板与 Members 别名
 * @note 小对象原地存储 (SBO, 16 字节), 大对象经引擎堆
 *       pebble::foundation::memory::heap 分配; 始终 nothrow 可移动;
 *       可拷贝性由接口本体的拷贝构造决定; 空 ploy 的成员调用抛
 *       bad_ploy_access, ployCast 类型不符抛 bad_ploy_cast.
 */
template <typename Interface>
class ploy final : public utilities::ploy_base<Interface> {
    using base_type = utilities::ploy_base<Interface>;

    static constexpr bool IsCopyable = std::is_copy_constructible_v<base_type>;

    /**
     * @brief 从同族 ploy 窃取存储: 移动字节并把 vtable 重基到本接口
     * @tparam Sub 源接口 (Interface 或经 ploy_extends 继承它的接口)
     * @param That 源 (按值传入的拷贝, 窃取后置空, 析构不再触碰)
     */
    template <typename Sub>
    void doAdoptFrom(ploy<Sub>&& That) noexcept {
        auto& Root = utilities::ploy_access::getRoot(*this);
        auto& SubRoot = utilities::ploy_access::getRoot(That);
        if (SubRoot.Vtable != nullptr) {
            SubRoot.Vtable->MoveTo(Root.Data, SubRoot.Data);
            Root.Vtable = &utilities::selectSubVtable<Interface>(
                *std::exchange(SubRoot.Vtable, nullptr));
        }
    }

public:
    ploy() = default;

    /**
     * @brief 从满足接口的任意类型构造 (隐式, 值语义: 拷贝/移动存入)
     * @tparam Ty 传入类型; 必须满足 ploy_interface<Ty, Interface>
     * @param Value 存入的值
     * @note 小于等于 16 字节且 nothrow 移动构造的类型原地存储;
     *       若本 ploy 可拷贝而 Ty 不可拷贝则编译期报错;
     *       基类引用传入将切片 (debug 构建断言拦截).
     */
    template <typename Ty>
        requires (!utilities::IsPloy<std::remove_cvref_t<Ty>>
                  && ploy_interface<std::remove_cvref_t<Ty>, Interface>)
    ploy(Ty&& Value) {
        using StoredType = std::remove_cvref_t<Ty>;
        static_assert(std::is_copy_constructible_v<StoredType> || !IsCopyable,
                      "ploy: 该接口的 ploy 可拷贝, 但存储类型不可拷贝, 拷贝将无法完成");
        assert(typeid(Value) == typeid(StoredType) && "ploy: 静态类型与动态类型不一致, 存储将切片");

        auto& Root = utilities::ploy_access::getRoot(*this);
        if constexpr (utilities::IsInSituStorage<StoredType>) {
            std::construct_at(utilities::getObjectPtr<StoredType>(Root.Data),
                              std::forward<Ty>(Value));
        } else {
            void* const Raw = memory::heap::instance().allocate(
                sizeof(StoredType), alignof(StoredType),
                memory::alloc_hints{.Lifetime = memory::ELifetime::Persistent});
            try {
                std::construct_at(static_cast<StoredType*>(Raw), std::forward<Ty>(Value));
            } catch (...) {
                memory::heap::instance().deallocate(Raw, sizeof(StoredType), alignof(StoredType));
                throw;
            }
            utilities::doStoreHeapPointer(Root.Data, Raw);
        }
        Root.Vtable = &utilities::getVtableFor<Interface, StoredType>();
    }

    /**
     * @brief 拷贝构造 (深拷贝存储对象)
     * @note 仅当接口本体可拷贝时可用 (存储不可拷贝类型时删除接口的拷贝构造).
     */
    ploy(ploy const& Other)
        requires std::is_copy_constructible_v<base_type>
    {
        auto& Root = utilities::ploy_access::getRoot(*this);
        auto const& OtherRoot = utilities::ploy_access::getRoot(Other);
        if (OtherRoot.Vtable != nullptr) {
            OtherRoot.Vtable->CopyTo(Root.Data, OtherRoot.Data);
            Root.Vtable = OtherRoot.Vtable;
        }
    }

    /**
     * @brief 移动构造 (nothrow, 源置空)
     */
    ploy(ploy&& Other) noexcept {
        doAdoptFrom<Interface>(std::move(Other));
    }

    /**
     * @brief 兼容转换构造: ploy<Sub> -> ploy<Interface>
     * @tparam Sub 经 ploy_extends 继承 Interface 的派生接口
     * @param That 源 (按值传入)
     * @note 存储不动, vtable 重基到父接口部分; 仅窃取该拷贝的 guts.
     */
    template <typename Sub>
        requires (std::derived_from<Sub, Interface> && !std::same_as<Sub, Interface>)
    ploy(ploy<Sub> That) {
        doAdoptFrom(std::move(That));
    }

    ~ploy() {
        reset();
    }

    /**
     * @brief 拷贝赋值 (copy-and-swap, 强异常保证)
     */
    ploy& operator=(ploy const& Other)
        requires std::is_copy_constructible_v<base_type>
    {
        if (this != &Other) {
            ploy Temporary(Other);
            swap(Temporary);
        }
        return *this;
    }

    /**
     * @brief 移动赋值 (源置空)
     */
    ploy& operator=(ploy&& Other) noexcept {
        if (this != &Other) {
            reset();
            doAdoptFrom<Interface>(std::move(Other));
        }
        return *this;
    }

    /**
     * @brief 从满足接口的任意类型赋值 (copy-and-swap, 强异常保证)
     */
    template <typename Ty>
        requires (!utilities::IsPloy<std::remove_cvref_t<Ty>>
                  && ploy_interface<std::remove_cvref_t<Ty>, Interface>)
    ploy& operator=(Ty&& Value) {
        ploy Temporary(std::forward<Ty>(Value));
        swap(Temporary);
        return *this;
    }

    /**
     * @brief 从派生接口的 ploy 赋值
     */
    template <typename Sub>
        requires (std::derived_from<Sub, Interface> && !std::same_as<Sub, Interface>)
    ploy& operator=(ploy<Sub> That) {
        ploy Temporary(std::move(That));
        swap(Temporary);
        return *this;
    }

    /**
     * @brief 销毁存储对象并置空
     */
    void reset() noexcept {
        auto& Root = utilities::ploy_access::getRoot(*this);
        if (Root.Vtable != nullptr) {
            Root.Vtable->Destroy(Root.Data);
            Root.Vtable = nullptr;
        }
    }

    /**
     * @brief 交换两个 ploy (只交换字节与 vtable 指针, 不触碰存储对象)
     */
    void swap(ploy& Other) noexcept {
        auto& Root = utilities::ploy_access::getRoot(*this);
        auto& OtherRoot = utilities::ploy_access::getRoot(Other);
        utilities::swapData(Root.Data, OtherRoot.Data);
        std::swap(Root.Vtable, OtherRoot.Vtable);
    }

    /**
     * @brief 是否为空 (O(1))
     */
    [[nodiscard]] bool isEmpty() const noexcept {
        return utilities::ploy_access::getRoot(*this).Vtable == nullptr;
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return !isEmpty();
    }
};

// ============================================================================
// 分发与查询
// ============================================================================
/**
 * @brief 接口方法内部分发的唯一入口
 * @tparam K 绑定序号 (对应 Members 列表中的位置)
 * @tparam This 当前对象 (总是接口方法里的 *this)
 * @param Self *this (或其等价物, 如多接口分发中的另一 ploy)
 * @param Args 成员函数的全部实参
 * @return 与接口方法返回类型一致
 * @note 每个接口方法一行分发: return ployCall<0>(*this, Args...);
 */
template <size_t K, typename This, typename... Args>
decltype(auto) ployCall(This&& Self, Args&&... Values) {
    return std::forward<This>(Self).template doPloyCall<K>(std::forward<Args>(Values)...);
}

/**
 * @brief 尝试取存储对象的指针 (类型不符返回空, 不抛异常)
 * @tparam Ty 请求类型 (存储时的无 cv 限定类型)
 * @param Poly ploy
 * @return 类型匹配时指向存储对象的指针, 否则 nullptr
 * @note 空 ploy 抛 bad_ploy_access.
 */
template <typename Ty, typename Interface>
Ty* ployCastPtr(ploy<Interface>& Poly) {
    auto& Root = utilities::ploy_access::getRoot(Poly);
    auto const* Vtable = utilities::ploy_access::getVtablePtr(Root);
    if (Vtable == nullptr) [[unlikely]] {
        raise<bad_ploy_access>("ployCast: 空 ploy 无法转换");
    }
    if (Vtable->TypeInfo() == typeid(Ty)) {
        return static_cast<Ty*>(Vtable->Address(utilities::ploy_access::getData(Root)));
    }
    return nullptr;
}

template <typename Ty, typename Interface>
Ty const* ployCastPtr(ploy<Interface> const& Poly) {
    auto const& Root = utilities::ploy_access::getRoot(Poly);
    auto const* Vtable = utilities::ploy_access::getVtablePtr(Root);
    if (Vtable == nullptr) [[unlikely]] {
        raise<bad_ploy_access>("ployCast: 空 ploy 无法转换");
    }
    if (Vtable->TypeInfo() == typeid(Ty)) {
        return static_cast<Ty const*>(Vtable->ConstAddress(utilities::ploy_access::getData(Root)));
    }
    return nullptr;
}

/**
 * @brief 取存储对象的引用 (类型不符抛 bad_ploy_cast, 空 ploy 抛 bad_ploy_access)
 * @tparam Ty 请求类型 (存储时的无 cv 限定类型)
 * @param Poly ploy
 * @return 存储对象的引用 (const ploy 返回 const 引用)
 */
template <typename Ty, typename Interface>
Ty& ployCast(ploy<Interface>& Poly) {
    if (Ty* Pointer = ployCastPtr<Ty>(Poly)) {
        return *Pointer;
    }
    raise<bad_ploy_cast>("ployCast: 存储类型与请求类型不符 (期望 {})", typeid(Ty).name());
}

template <typename Ty, typename Interface>
Ty const& ployCast(ploy<Interface> const& Poly) {
    if (Ty const* Pointer = ployCastPtr<Ty>(Poly)) {
        return *Pointer;
    }
    raise<bad_ploy_cast>("ployCast: 存储类型与请求类型不符 (期望 {})", typeid(Ty).name());
}

/**
 * @brief 查询是否为空 (O(1))
 */
template <typename Interface>
bool ployEmpty(ploy<Interface> const& Poly) noexcept {
    return utilities::ploy_access::getVtablePtr(utilities::ploy_access::getRoot(Poly)) == nullptr;
}

/**
 * @brief 查询存储对象的 type_info (空 ploy 返回 typeid(void))
 */
template <typename Interface>
std::type_info const& ployType(ploy<Interface> const& Poly) noexcept {
    auto const& Root = utilities::ploy_access::getRoot(Poly);
    auto const* Vtable = utilities::ploy_access::getVtablePtr(Root);
    if (Vtable == nullptr) {
        return typeid(void);
    }
    return Vtable->TypeInfo();
}

/**
 * @brief 非成员 swap
 */
template <typename Interface>
void swap(ploy<Interface>& Lhs, ploy<Interface>& Rhs) noexcept {
    Lhs.swap(Rhs);
}

} // namespace pebble::foundation
