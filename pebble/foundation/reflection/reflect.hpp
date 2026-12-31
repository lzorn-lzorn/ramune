#pragma once
// Reflect.hpp — 运行时反射统一入口(foundation::reflection 重写版)。
//
// 分层:
//   type_id / type_shape / trait_flags — 编译期事实的运行时表示(身份/形态/特征)
//   type_meta(+type_ops/attribute_set) — 稳定 IR(成员/构造/继承/枚举/依赖)
//   Value(ValueRef/value_box)        — 类型擦除值载体(借用锚/共享/独占/SBO)
//   Registry                         — declare/define/resolve 三阶段注册管线
//   Entry / Invoker                  — 条目描述符与类型擦除调用胶水
//   Producer                         — 注册宏与注册器(foundation 内部接线 serde 桥)
//
// 核心 IR 不感知任何消费者; Producer 是唯一知道 serde 的头(与旧版
// Reflect.hpp 包含 SerdeReflect.hpp 的接线方式一致)。

#include <foundation/reflection/impl/type_name.hpp>
#include <foundation/reflection/trait_flags.hpp>
#include <foundation/reflection/type_id.hpp>
#include <foundation/reflection/type_shape.hpp>
#include <foundation/reflection/type_ops.hpp>
#include <foundation/reflection/attribute_set.hpp>
#include <foundation/reflection/type_meta.hpp>
#include <foundation/reflection/value.hpp>
#include <foundation/reflection/registry.hpp>
#include <foundation/reflection/entry.hpp>
#include <foundation/reflection/invoker.hpp>
#include <foundation/reflection/producer.hpp>
