#pragma once
// type_meta.hpp — 运行时元对象 Schema(核心 IR)。
//
// type_meta 是稳定中间表示: 宏/手写/C++26 反射只是它的生产者, 序列化/
// 脚本绑定/编辑器只是它的消费者, 两者互不感知。本头只做声明; 注册、
// 校验、拓扑在 Registry.hpp。

#include <cstdint>
#include <cstddef>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <foundation/reflection/attribute_set.hpp>
#include <foundation/reflection/type_id.hpp>
#include <foundation/reflection/type_ops.hpp>
#include <foundation/reflection/type_shape.hpp>
#include <foundation/reflection/trait_flags.hpp>

namespace foundation{
class value_box;
struct value_ref;
struct type_meta;

/**
 * @brief 值存储语义(默认策略结果, 属性可覆盖)
 */
enum class EStorageKind : u8 { Value, Borrow, Shared, Unique, Opaque };

/**
 * @brief 借用保活锚(借用者存活期间持有 owner 引用计数)
 */
using anchor_type = std::shared_ptr<const void>;

/**
 * @brief 无效成员索引哨兵
 */
inline constexpr usize GNoIndex = std::numeric_limits<usize>::max();

/**
 * @brief 类型擦除调用帧(Invoker 的输入/输出通道)
 */
struct call_frame {
    void*                      Self = nullptr;    // 方法 this; 构造调用 = 未构造槽; 静态/自由函数 = nullptr
    std::span<const value_ref> Args;              // 已解出的实参视图(生命周期覆盖整个调用)
    value_box*                 Result  = nullptr; // 输出槽(无返回可为 nullptr)
    const void*                Aux     = nullptr; // 消费者私有上下文
    void*                      Scratch = nullptr; // 参数临时区(Invoker 内部转 ScratchFrame)
    anchor_type                SelfAnchor;        // self 的保活锚(借用返回时复制给结果)
};

/**
 * @brief 类型擦除调用函数指针(失败抛 foundation 异常)
 */
using invoker = void (*)(call_frame&);

/**
 * @brief 基类信息(含虚继承调整)
 */
struct base_meta {
    type_id   BaseId;        // 基类身份
    ptrdiff_t Offset    = 0; // 非虚继承: 派生 → 基 字节偏移
    bool      IsVirtual = false;
    bool      IsPublic  = true;

    void*(*          AdjustToBase)(void*) = nullptr; // 虚继承: 偏移不定, 走编译期调整函数
    const type_meta* Target               = nullptr; // resolve 期填充(指向注册表)
};

/**
 * @brief 参数元信息
 */
struct param_meta {
    std::string     Name;                             // 空 = 未命名位置参数
    u32             Shape = GNoShape;                 // 完整形状索引(const T& / T* / shared_ptr<T>…)
    type_id         LeafType;                         // 叶子用户类型(无则空)
    EStorageKind    Storage    = EStorageKind::Value; // 默认策略结果
    bool            Nullable   = false;               // 指针/optional 允许空
    bool            HasDefault = false;
    attribute_value DefaultLiteral; // resolve 期按形状解析属性文本
    attribute_set   Attributes;
};

/**
 * @brief 方法/自由函数元信息(重载组的一个成员)
 */
struct method_meta {
    std::vector<param_meta> Params;
    u32                     ReturnShape = GNoShape;
    type_id                 ReturnType; // 叶子用户类型(无则空)
    EStorageKind            ReturnStorage = EStorageKind::Value;
    bool                    IsConst       = false;
    bool                    IsStatic      = false;
    bool                    IsVirtual     = false; // 近似: 多态类的成员即视为虚分派候选
    bool                    IsNoexcept    = false;
    bool                    IsDeleted     = false;
    i32                     Priority      = 0; // 显式分发优先级
    u32                     MinArity      = 0; // resolve 期按默认参数计算
    u32                     MaxArity      = 0;
    invoker                 Invoke        = nullptr;
    attribute_set           Attributes;
};

/**
 * @brief 同名重载组(一组一个分发器)
 */
struct overload_group {
    std::string              Name;
    std::vector<method_meta> Overloads;
    attribute_set            Attributes;
};

/**
 * @brief 字段访问器(编译期生成; 位域/静态必须走它)
 */
struct field_access {
    void (*Get)(const void* Self, value_box& Out) = nullptr; // 读字段(值拷贝进槽)
    void (*Set)(void* Self, const value_ref& In)  = nullptr; // 写字段(类型/可写性不满足则抛)
};

/**
 * @brief 字段元信息
 */
struct field_meta {
    std::string   Name;
    u32           Shape  = GNoShape;
    usize         Offset = 0; // 编译期由成员指针算出; 位域无效
    field_access  Access;
    bool          IsStatic   = false;
    bool          IsConst    = false;
    bool          IsBitField = false;
    bool          IsPublic   = true;
    attribute_set Attributes;
};

/**
 * @brief 属性(getter/setter 方法对合成; 索引在 type_meta.Methods 内)
 */
struct property_meta {
    std::string   Name;
    usize         GetterGroup    = GNoIndex;
    usize         GetterOverload = GNoIndex;
    usize         SetterGroup    = GNoIndex;
    usize         SetterOverload = GNoIndex;
    bool          HasSetter      = false;
    attribute_set Attributes;
};

/**
 * @brief 构造器元信息
 */
struct constructor_meta {
    std::string             Name; // "" 默认构造 / "fromXYZ" 命名构造
    std::vector<param_meta> Params;
    bool                    IsExplicit = false;
    bool                    IsNoexcept = false;
    bool                    IsDeleted  = false;
    invoker                 Invoke     = nullptr; // Self 指向未构造内存
    attribute_set           Attributes;
};

/**
 * @brief 枚举项元信息
 */
struct enum_value_meta {
    std::string   Name;
    i64           Value = 0;
    attribute_set Attributes;
};

/**
 * @brief 模块元信息(自由函数/类型挂载容器)
 * @note Namespaces: 模块所在 C++ 命名空间(逐层保存, 与 type_meta.Namespaces 同约定)。
 *       不同命名空间下的同名模块经限定名区分, 语义与 C++ namespace 一致。
 */
struct module_meta {
    std::string                 Name;
    std::vector<std::string>    Namespaces; // 所在命名空间逐层段(空 = 全局作用域/未指定)
    std::vector<type_id>        Types;
    std::vector<overload_group> Functions;
    std::vector<std::string>    SubModules;
    std::vector<std::string>    DependsOn;
    attribute_set               Attributes;
};

/**
 * @brief 类型主描述(运行时元对象)
 */
struct type_meta {
    type_id                  Id;
    std::string              Name; // 短名 "Vec3"
    std::vector<std::string> Namespaces;
    ETypeKind                Kind = ETypeKind::UserClass; // UserClass / Enum

    // ── 布局与生命周期 ──
    usize      Size      = 0;
    usize      Alignment = 1;
    ETraitFlag Traits    = ETraitFlag::None;
    u32        SelfShape = GNoShape; // 本类型自身的驻留形状索引

    // ── 关系 ──
    std::vector<base_meta>       Bases;
    std::vector<constructor_meta> Constructors;
    std::vector<overload_group>  Methods;
    std::vector<field_meta>      Fields;
    std::vector<property_meta>   Properties;
    std::vector<enum_value_meta>   Enumerators;
    std::vector<type_id>         NestedTypes;

    // ── 操作与注解 ──
    type_ops         Ops;
    attribute_set    Attributes;
    std::vector<u32> Dependencies; // 签名/字段/基类引用的形状索引(去重)

    // ── 注册簿记(消费者不可修改) ──
    u32                      DeclaredAt     = 0;
    bool                     IsFullyDefined = false; // define 完成、可安全读取
    bool                     IsValidated    = false;
    std::vector<std::string> ValidationErrors;
};
} // namespace foundation
