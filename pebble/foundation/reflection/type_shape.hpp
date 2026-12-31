#pragma once
// type_shape.hpp — 类型代数树(编译期下沉的运行时形态描述)。
//
// 把 C++ 类型系统(指针/引用/智能指针/容器/optional/枚举/用户类型)编译期
// 冻结为一棵 constexpr 节点树(impl::ShapeNode), 注册期在 TypeRegistry 内
// 去重驻留成 u32 索引; 消费端按形状写通用转换规则, 而不是按类型写
// 模板特化 —— 这是"绑定引擎是普通运行时代码"的机制保证。

#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <foundation/reflection/type_id.hpp>

namespace foundation{
/**
 * @brief 形状类别(第一层判别)
 */
enum class ETypeKind : u8 {
    Void,
    Bool,
    Int,
    UInt,
    Float,
    Enum,         // 指向注册表中的枚举 type_meta(LeafHash)
    String,       // std::string
    StringView,   // std::string_view 等视图
    CString,      // const char* / char*
    Pointer,      // 带 const 标记; Pointee 子形状
    Reference,    // 带 const 标记; Pointee 子形状
    SmartPointer, // shared/unique/weak; Pointee 目标形状
    Optional,     // Pointee 内层形状
    Container,    // Array/StringMap/Set; Pointee 元素形状
    Function,     // 自由函数/回调(签名另行描述)
    UserClass,    // 指向注册表中的类 type_meta(LeafHash)
    Handle,       // GId/Handle/OpaquePtr 类句柄
};

/**
 * @brief 容器类别
 */
enum class EContainerKind : u8 { Array, StringMap, Set };

/**
 * @brief 无效形状索引哨兵
 */
inline constexpr u32 GNoShape = std::numeric_limits<u32>::max();

/**
 * @brief 运行时形态描述(驻留在 TypeRegistry 的形状表内)
 */
struct type_shape {
    ETypeKind      Kind      = ETypeKind::Void;
    u8             Width     = 0; // 标量字节宽
    bool           IsSigned  = false;
    bool           IsConst   = false; // 本层 const 限定
    u64            LeafHash  = 0;     // UserClass/Enum 的限定名哈希
    u32            Pointee   = GNoShape;
    EContainerKind Container = EContainerKind::Array;
};

namespace reflection{
// ---- 形态检测(形状树构建与叶子遍历共用) ----
template <typename Ty>
struct IsSharedPtr : std::false_type {
};

template <typename Ty>
struct IsSharedPtr<std::shared_ptr<Ty>> : std::true_type {
};

template <typename Ty>
struct IsUniquePtr : std::false_type {
};

template <typename Ty>
struct IsUniquePtr<std::unique_ptr<Ty>> : std::true_type {
};

template <typename Ty>
struct IsWeakPtr : std::false_type {
};

template <typename Ty>
struct IsWeakPtr<std::weak_ptr<Ty>> : std::true_type {
};

template <typename Ty>
struct IsOptional : std::false_type {
};

template <typename Ty>
struct IsOptional<std::optional<Ty>> : std::true_type {
};

template <typename Ty>
struct IsVector : std::false_type {
};

template <typename Ty, typename A>
struct IsVector<std::vector<Ty, A>> : std::true_type {
};

template <typename Ty>
struct IsStringMap : std::false_type {
};

template <typename V, typename... R>
struct IsStringMap<std::map<std::string, V, R...>> : std::true_type {
};

template <typename V, typename... R>
struct IsStringMap<std::unordered_map<std::string, V, R...>> : std::true_type {
};

template <typename Ty>
struct IsSet : std::false_type {
};

template <typename V, typename... R>
struct IsSet<std::set<V, R...>> : std::true_type {
};

// ---- 编译期形状节点树(驻留遍历的输入) ----
struct shape_node {
    ETypeKind         Kind      = ETypeKind::Void;
    u8                Width     = 0;
    bool              IsSigned  = false;
    bool              IsConst   = false;
    u64               LeafHash  = 0;
    EContainerKind    Container = EContainerKind::Array;
    const shape_node* Pointee   = nullptr;
};

template <typename Ty>
[[nodiscard]] consteval shape_node makeShapeNode();

template <typename Ty>
inline constexpr shape_node GShapeNodeOf = makeShapeNode<Ty>();

template <typename Ty>
[[nodiscard]] consteval shape_node makeShapeNode() {
    if constexpr (std::is_void_v<Ty>) {
        return {ETypeKind::Void};
    }
    else if constexpr (std::is_same_v<Ty, bool>) {
        return {ETypeKind::Bool, 1};
    }
    else if constexpr (std::is_integral_v<Ty>) {
        return {
            std::is_signed_v<Ty> ? ETypeKind::Int : ETypeKind::UInt,
            sizeof(Ty),
            std::is_signed_v<Ty>
        };
    }
    else if constexpr (std::is_floating_point_v<Ty>) {
        return {ETypeKind::Float, sizeof(Ty), true};
    }
    else if constexpr (std::is_enum_v<Ty>) {
        return {
            ETypeKind::Enum,
            sizeof(Ty),
            std::is_signed_v<std::underlying_type_t<Ty>>,
            false,
            getTypeHashOf<Ty>()
        };
    }
    else if constexpr (std::is_same_v<std::remove_cv_t<Ty>, std::string>) {
        return {ETypeKind::String};
    }
    else if constexpr (std::is_pointer_v<Ty>) {
        if constexpr (std::is_same_v<std::remove_cv_t<std::remove_pointer_t<Ty>>, char>) {
            return {ETypeKind::CString};
        }
        else {
            return {
                ETypeKind::Pointer,
                0,
                false,
                false,
                0,
                EContainerKind::Array,
                &GShapeNodeOf<std::remove_pointer_t<Ty>>
            };
        }
    }
    else if constexpr (std::is_reference_v<Ty>) {
        return {
            ETypeKind::Reference,
            0,
            false,
            std::is_const_v<std::remove_reference_t<Ty>>,
            0,
            EContainerKind::Array,
            &GShapeNodeOf<std::remove_cvref_t<Ty>>
        };
    }
    else if constexpr (IsSharedPtr<std::remove_cv_t<Ty>>::value) {
        return {
            ETypeKind::SmartPointer,
            0,
            false,
            false,
            0,
            EContainerKind::Array,
            &GShapeNodeOf<typename std::remove_cv_t<Ty>::element_type>
        };
    }
    else if constexpr (IsUniquePtr<std::remove_cv_t<Ty>>::value) {
        return {
            ETypeKind::SmartPointer,
            0,
            false,
            false,
            0,
            EContainerKind::Array,
            &GShapeNodeOf<typename std::remove_cv_t<Ty>::element_type>
        };
    }
    else if constexpr (IsWeakPtr<std::remove_cv_t<Ty>>::value) {
        return {
            ETypeKind::SmartPointer,
            0,
            false,
            false,
            0,
            EContainerKind::Array,
            &GShapeNodeOf<typename std::remove_cv_t<Ty>::element_type>
        };
    }
    else if constexpr (IsOptional<std::remove_cv_t<Ty>>::value) {
        return {
            ETypeKind::Optional,
            0,
            false,
            false,
            0,
            EContainerKind::Array,
            &GShapeNodeOf<typename std::remove_cv_t<Ty>::value_type>
        };
    }
    else if constexpr (IsVector<std::remove_cv_t<Ty>>::value) {
        return {
            ETypeKind::Container,
            0,
            false,
            false,
            0,
            EContainerKind::Array,
            &GShapeNodeOf<typename std::remove_cv_t<Ty>::value_type>
        };
    }
    else if constexpr (IsStringMap<std::remove_cv_t<Ty>>::value) {
        return {
            ETypeKind::Container,
            0,
            false,
            false,
            0,
            EContainerKind::StringMap,
            &GShapeNodeOf<typename std::remove_cv_t<Ty>::mapped_type>
        };
    }
    else if constexpr (IsSet<std::remove_cv_t<Ty>>::value) {
        return {
            ETypeKind::Container,
            0,
            false,
            false,
            0,
            EContainerKind::Set,
            &GShapeNodeOf<typename std::remove_cv_t<Ty>::value_type>
        };
    }
    else if constexpr (std::is_convertible_v<Ty, std::string_view> &&
                       !std::is_same_v<std::remove_cv_t<Ty>, std::string>) {
        return {ETypeKind::StringView};
    }
    else {
        return {ETypeKind::UserClass, 0, false, false, getTypeHashOf<Ty>()};
    }
}
} // namespace impl

/**
 * @brief 形状驻留键(结构 + 叶子哈希 + 递归 Pointee 决定唯一性)
 * @param Node 编译期形状节点
 * @return 64 位键
 * @note 修复: 原实现不含 Pointee, 导致 "const T&" 与 "const U&" 等
 *       顶层同结构不同目标的形状被错误合并(驻留槽 Pointee 被首个占用者决定)
 */
[[nodiscard]] constexpr u64 getShapeKeyOf(const reflection::shape_node& Node) noexcept {
    const u8 Bytes[] = {
        static_cast<u8>(Node.Kind),
        Node.Width,
        static_cast<u8>(Node.IsSigned ? 1u : 0u),
        // 显式收窄: clang 拒绝
        static_cast<u8>(Node.IsConst ? 1u : 0u),
        // 隐式 bool→u8 收窄
        static_cast<u8>(Node.Container),
        static_cast<u8>(Node.LeafHash & 0xFFu),
        static_cast<u8>((Node.LeafHash >> 8) & 0xFFu),
        static_cast<u8>((Node.LeafHash >> 16) & 0xFFu),
        static_cast<u8>((Node.LeafHash >> 24) & 0xFFu),
        static_cast<u8>((Node.LeafHash >> 32) & 0xFFu),
        static_cast<u8>((Node.LeafHash >> 40) & 0xFFu),
        static_cast<u8>((Node.LeafHash >> 48) & 0xFFu),
        static_cast<u8>((Node.LeafHash >> 56) & 0xFFu),
    };
    u64 Key = reflection::fnv1aBytes(Bytes, sizeof(Bytes));
    if (Node.Pointee) {
        const u64 Sub = getShapeKeyOf(*Node.Pointee);
        for (usize Index = 0; Index < sizeof(Sub); ++Index) {
            Key ^= static_cast<u8>((Sub >> (Index * 8)) & 0xFFu);
            Key *= 1099511628211ULL;
        }
    }
    return Key;
}
} // namespace foundation
