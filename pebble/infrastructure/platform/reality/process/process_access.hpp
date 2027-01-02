// process_access.hpp —— process 析构的公共实现(内联).
//
// 定位: process 析构需要 platform_related_process 的完整类型(析构其
// unique_ptr 成员, 并从进程树摘除节点), 而该类型由各平台后端定义 ——
// 因此公共实现以内联形式放在本头文件, 仅由三个平台后端 TU 在
// platform_related_process 定义之后包含, 保证"一处定义、三处编译".
// 元数据访问器已内联在 process.hpp(经进程树注册表查找, 不依赖平台类型).
//
// 注意: 成员定义使用全限定名, 不重开 namespace —— 在平台后端 TU 中
// 本头文件位于已开启的 namespace 内部, 且其前刚以限定名定义了嵌套类
// platform_related_process, 此组合会触发 clang 的解析缺陷
// ("cannot define or redeclare ... here because namespace ... does not
// enclose ..."); 全限定定义完全等价且规避该缺陷.
// 不对外, 也不被公共 TU 包含.

#pragma once

#include <infrastructure/platform/reality/process/process.hpp>
#include <infrastructure/platform/reality/process/process_tree.hpp>

// ---- 析构: 从进程树摘除(子节点重挂到 self 根)后销毁平台状态 -------------

inline pebble::infra::platform::process::~process() {
    if (ProcessState) {
        pebble::infra::platform::impl::process_tree::self().detach(*ProcessState);
    }
}
