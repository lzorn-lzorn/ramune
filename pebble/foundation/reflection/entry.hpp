#pragma once
// Entry.hpp — 注册条目描述符 + 函数签名萃取 + 参数元信息构建。
//
// METHOD/FIELD/CTOR/... 宏展开为条目对象(编译期携带成员指针/
// 类型, 运行期携带名字/属性); fillEntries 按条目类型(if constexpr)分派
// 填充 type_meta。FunctionTraits 覆盖成员函数指针的全部限定形态
// (const / & / && / noexcept)与自由函数指针。

#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <foundation/reflection/attribute_set.hpp>
#include <foundation/reflection/registry.hpp>
#include <foundation/reflection/type_meta.hpp>
#include <foundation/common.hpp>

namespace foundation{
namespace reflection{
// ========================= 函数签名萃取 =========================

template <typename Ty>
struct function_traits;

// 自由函数指针
template <typename R, typename... A>
struct function_traits<R (*)(A...)> {
    using class_type                       = void;
    using return_type                      = R;
    using arguments                        = std::tuple<A...>;
    static constexpr bool IsMemberFunction = false;
    static constexpr bool IsConst          = false;
    static constexpr bool IsNoexcept       = false;
    static constexpr bool IsLValueRef      = false;
    static constexpr bool IsRValueRef      = false;
};

template <typename R, typename... A>
struct function_traits<R (*)(A...) noexcept> : function_traits<R (*)(A...)> {
    static constexpr bool IsNoexcept = true;
};

// 成员函数指针(含全部 cv/ref/noexcept 限定形态)
template <typename R, typename C, typename... A>
struct function_traits<R (C::*)(A...)> {
    using class_type                       = C;
    using return_type                      = R;
    using arguments                        = std::tuple<A...>;
    static constexpr bool IsMemberFunction = true;
    static constexpr bool IsConst          = false;
    static constexpr bool IsNoexcept       = false;
    static constexpr bool IsLValueRef      = false;
    static constexpr bool IsRValueRef      = false;
};

template <typename R, typename C, typename... A>
struct function_traits<R (C::*)(A...) const> : function_traits<R (C::*)(A...)> {
    static constexpr bool IsConst = true;
};

template <typename R, typename C, typename... A>
struct function_traits<R (C::*)(A...) &> : function_traits<R (C::*)(A...)> {
    static constexpr bool IsLValueRef = true;
};

template <typename R, typename C, typename... A>
struct function_traits<R (C::*)(A...) const &> : function_traits<R (C::*)(A...)> {
    static constexpr bool IsConst     = true;
    static constexpr bool IsLValueRef = true;
};

template <typename R, typename C, typename... A>
struct function_traits<R (C::*)(A...) &&> : function_traits<R (C::*)(A...)> {
    static constexpr bool IsRValueRef = true;
};

template <typename R, typename C, typename... A>
struct function_traits<R (C::*)(A...) const &&> : function_traits<R (C::*)(A...)> {
    static constexpr bool IsConst     = true;
    static constexpr bool IsRValueRef = true;
};

template <typename R, typename C, typename... A>
struct function_traits<R (C::*)(A...) noexcept> : function_traits<R (C::*)(A...)> {
    static constexpr bool IsNoexcept = true;
};

template <typename R, typename C, typename... A>
struct function_traits<R (C::*)(A...) const noexcept> : function_traits<R (C::*)(A...)> {
    static constexpr bool IsConst    = true;
    static constexpr bool IsNoexcept = true;
};

template <typename R, typename C, typename... A>
struct function_traits<R (C::*)(A...) & noexcept> : function_traits<R (C::*)(A...)> {
    static constexpr bool IsLValueRef = true;
    static constexpr bool IsNoexcept  = true;
};

template <typename R, typename C, typename... A>
struct function_traits<R (C::*)(A...) const & noexcept> : function_traits<R (C::*)(A...)> {
    static constexpr bool IsConst     = true;
    static constexpr bool IsLValueRef = true;
    static constexpr bool IsNoexcept  = true;
};

template <typename R, typename C, typename... A>
struct function_traits<R (C::*)(A...) && noexcept> : function_traits<R (C::*)(A...)> {
    static constexpr bool IsRValueRef = true;
    static constexpr bool IsNoexcept  = true;
};

template <typename R, typename C, typename... A>
struct function_traits<R (C::*)(A...) const && noexcept> : function_traits<R (C::*)(A...)> {
    static constexpr bool IsConst     = true;
    static constexpr bool IsRValueRef = true;
    static constexpr bool IsNoexcept  = true;
};

// ========================= 静态成员检测 =========================

/**
 * @brief 类型所属模块(注册宏未提供时为空; 叶子类型依赖边用它取默认模块)
 * @note 模块归属由注册选项(MODULE_NAME tag)在注册期提供, 非类成员
 */
template <typename Ty, typename = void>
struct module_of {
    static constexpr std::string_view Value = {};
};

// ========================= 默认存储/可空判定 =========================

template <typename A>
[[nodiscard]] constexpr EStorageKind defaultStorageOf() noexcept {
    if constexpr (std::is_reference_v<A>) {
        return EStorageKind::Borrow;
    }
    else if constexpr (std::is_pointer_v<A>) {
        return EStorageKind::Borrow;
    }
    else if constexpr (IsSharedPtr<std::remove_cv_t<A>>::value) {
        return EStorageKind::Shared;
    }
    else if constexpr (IsUniquePtr<std::remove_cv_t<A>>::value) {
        return EStorageKind::Unique;
    }
    else {
        return EStorageKind::Value;
    }
}

template <typename A>
[[nodiscard]] constexpr bool defaultNullableOf() noexcept {
    if constexpr (std::is_pointer_v<A>) {
        return true;
    }
    else if constexpr (IsOptional<std::remove_cv_t<A>>::value) {
        return true;
    }
    else {
        return false;
    }
}

// ========================= 叶子用户类型(依赖边用) =========================

template <typename Ty>
struct leaf_type_id_of {
    static type_id make() {
        if constexpr (std::is_pointer_v<Ty>) {
            return leaf_type_id_of<std::remove_pointer_t<Ty>>::make();
        }
        else if constexpr (std::is_reference_v<Ty>) {
            return leaf_type_id_of<std::remove_reference_t<Ty>>::make();
        }
        else if constexpr (IsSharedPtr<std::remove_cv_t<Ty>>::value) {
            return leaf_type_id_of<typename std::remove_cv_t<Ty>::element_type>::make();
        }
        else if constexpr (IsUniquePtr<std::remove_cv_t<Ty>>::value) {
            return leaf_type_id_of<typename std::remove_cv_t<Ty>::element_type>::make();
        }
        else if constexpr (IsWeakPtr<std::remove_cv_t<Ty>>::value) {
            return leaf_type_id_of<typename std::remove_cv_t<Ty>::element_type>::make();
        }
        else if constexpr (IsOptional<std::remove_cv_t<Ty>>::value) {
            return leaf_type_id_of<typename std::remove_cv_t<Ty>::value_type>::make();
        }
        else if constexpr (IsVector<std::remove_cv_t<Ty>>::value) {
            return leaf_type_id_of<typename std::remove_cv_t<Ty>::value_type>::make();
        }
        else if constexpr (IsStringMap<std::remove_cv_t<Ty>>::value) {
            return leaf_type_id_of<typename std::remove_cv_t<Ty>::mapped_type>::make();
        }
        else if constexpr (IsSet<std::remove_cv_t<Ty>>::value) {
            return leaf_type_id_of<typename std::remove_cv_t<Ty>::value_type>::make();
        }
        else if constexpr (std::is_enum_v<Ty>) {
            return getTypeIdOf<Ty>(module_of<Ty>::Value);
        }
        else if constexpr (std::is_class_v<Ty> &&
                           !std::is_same_v<Ty, std::string> &&
                           !std::is_convertible_v<Ty, std::string_view>) {
            return getTypeIdOf<Ty>(module_of<Ty>::Value);
        }
        else {
            return type_id {};
        }
    }
};
} // namespace impl

/**
 * @brief 单参数 → param_meta(形状驻留 + 叶子类型 + 默认存储策略)
 */
template <typename A>
[[nodiscard]] param_meta buildParam() {
    param_meta Param;
    Param.Shape    = type_registry::instance().internShape(reflection::GShapeNodeOf<A>);
    Param.LeafType = reflection::leaf_type_id_of<A>::make();
    Param.Storage  = reflection::defaultStorageOf<A>();
    Param.Nullable = reflection::defaultNullableOf<A>();
    return Param;
}

template <typename Tuple>
[[nodiscard]] std::vector<param_meta> buildParamsFromTuple();

template <typename... A>
[[nodiscard]] std::vector<param_meta> buildParamsFromTupleImpl(std::tuple<A...>*) {
    std::vector<param_meta> Out;
    Out.reserve(sizeof...(A));
    (Out.push_back(buildParam<A>()), ...);
    return Out;
}

/**
 * @brief 由参数类型元组构建 param_meta 表(编译期展开, 运行期驻留形状)
 */
template <typename Tuple>
[[nodiscard]] std::vector<param_meta> buildParamsFromTuple() {
    return buildParamsFromTupleImpl(static_cast<Tuple*>(nullptr));
}

// ========================= 注册条目描述符(宏展开产物) =========================
// 每个条目携带全部类别标志(仅所属类为 true), 供 fillOne 的 if constexpr 探测。

/**
 * @brief 方法条目(成员函数指针; 静态成员指针亦经 FunctionTraits 区分)
 */
template <auto FnPtr>
struct method_entry {
    static constexpr auto Fn          = FnPtr;
    static constexpr bool IsMethod    = true;
    static constexpr bool IsField     = false;
    static constexpr bool IsCtor      = false;
    static constexpr bool IsProperty  = false;
    static constexpr bool IsFunction  = false;
    static constexpr bool IsLambda    = false;
    static constexpr bool IsOption    = false;
    static constexpr bool IsModuleOpt = false;
    static constexpr bool IsBaseOpt   = false;
    static constexpr bool IsAttrsOpt  = false;
    std::string_view      Name;
    attribute_set         Attributes;
};

/**
 * @brief 字段条目(成员对象指针; IsBitField 供 FIELD_BIT 使用)
 */
template <auto FnPtr>
struct field_entry {
    static constexpr auto Fn          = FnPtr;
    static constexpr bool IsMethod    = false;
    static constexpr bool IsField     = true;
    static constexpr bool IsCtor      = false;
    static constexpr bool IsProperty  = false;
    static constexpr bool IsFunction  = false;
    static constexpr bool IsLambda    = false;
    static constexpr bool IsOption    = false;
    static constexpr bool IsModuleOpt = false;
    static constexpr bool IsBaseOpt   = false;
    static constexpr bool IsAttrsOpt  = false;
    bool                  IsBitField  = false;
    std::string_view      Name;
    attribute_set         Attributes;
};

/**
 * @brief 构造器条目(参数类型在模板实参; 名字/属性在实例)
 */
template <typename Ty, typename... A>
struct ctor_entry {
    static constexpr bool IsMethod    = false;
    static constexpr bool IsField     = false;
    static constexpr bool IsCtor      = true;
    static constexpr bool IsProperty  = false;
    static constexpr bool IsFunction  = false;
    static constexpr bool IsLambda    = false;
    static constexpr bool IsOption    = false;
    static constexpr bool IsModuleOpt = false;
    static constexpr bool IsBaseOpt   = false;
    static constexpr bool IsAttrsOpt  = false;
    using target                      = Ty;
    using arguments                   = std::tuple<A...>;
    std::string_view Name;
    attribute_set    Attributes;
};

/**
 * @brief 属性条目(getter/setter 名字在实例; 由 fill 期按名解析成索引)
 */
struct property_entry {
    static constexpr bool IsMethod    = false;
    static constexpr bool IsField     = false;
    static constexpr bool IsCtor      = false;
    static constexpr bool IsProperty  = true;
    static constexpr bool IsFunction  = false;
    static constexpr bool IsLambda    = false;
    static constexpr bool IsOption    = false;
    static constexpr bool IsModuleOpt = false;
    static constexpr bool IsBaseOpt   = false;
    static constexpr bool IsAttrsOpt  = false;
    std::string           Name;
    std::string           GetterName;
    std::string           SetterName; // 空 = 只读
    attribute_set         Attributes;
};

/**
 * @brief 自由函数条目
 */
template <auto FnPtr>
struct function_entry {
    static constexpr auto Fn          = FnPtr;
    static constexpr bool IsMethod    = false;
    static constexpr bool IsField     = false;
    static constexpr bool IsCtor      = false;
    static constexpr bool IsProperty  = false;
    static constexpr bool IsFunction  = true;
    static constexpr bool IsLambda    = false;
    static constexpr bool IsOption    = false;
    static constexpr bool IsModuleOpt = false;
    static constexpr bool IsBaseOpt   = false;
    static constexpr bool IsAttrsOpt  = false;
    std::string_view      Name;
    attribute_set         Attributes;
};

// ========================= 重载成组 =========================

/**
 * @brief 把方法并入同名重载组(无则建组)
 * @param Groups 组表
 * @param Name 方法名
 * @param Method 方法元信息
 * @return 组索引
 */
[[nodiscard]] inline usize mergeIntoGroup(std::vector<overload_group>& Groups,
                                          std::string_view             Name,
                                          method_meta&&                Method) {
    for (usize Index = 0; Index < Groups.size(); ++Index) {
        if (Groups[Index].Name == Name) {
            Groups[Index].Overloads.push_back(std::move(Method));
            return Index;
        }
    }
    overload_group Group;
    Group.Name = std::string {Name};
    Group.Overloads.push_back(std::move(Method));
    Groups.push_back(std::move(Group));
    return Groups.size() - 1;
}
} // namespace foundation
