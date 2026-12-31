# InfraNewMem — 全新内存子系统(header-only + 可选全局 new 覆盖 TU)
#
# 设计目标(与旧 InfraMemory 的关系): 全新实现, 不追求兼容。
#   * 算法层(策略)与内存提供者(来源)经 concept 解耦, 无虚函数;
#   * 零引擎依赖: 只使用 C++ 标准库;
#   * 监控/保护/空闲链混淆/UAF 隔离全部编译期可选, 关闭时零开销;
#   * 目录按轴划分: core / source / strategy / frame / monitor / protect / gc / facade。
#
# 对外: 消费者 target_link_libraries(... InfraNewMem) 后
#   #include <foundation/memory/facade/heap.hpp> 等(公共头见各 facade)。

add_library(InfraNewMem INTERFACE)
add_library(Infra::NewMem ALIAS InfraNewMem)

target_include_directories(InfraNewMem INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_compile_features(InfraNewMem INTERFACE cxx_std_23)

# ---- 编译期可选能力(默认全关 = 零开销) ----
option(NEWMEM_ENABLE_MONITORING          "Enable counters/event-ring/live-registry monitoring" OFF)
option(NEWMEM_ENABLE_GUARDS              "Enable guard headers + canary + poisoning" OFF)
option(NEWMEM_ENABLE_FREELIST_PROTECTION "Enable free-list next-pointer obfuscation" OFF)
option(NEWMEM_ENABLE_UAF_QUARANTINE      "Enable deferred-free quarantine (UAF window)" OFF)
option(NEWMEM_ENABLE_GLOBAL_NEW          "Build and enable global operator new/delete override" OFF)
option(NEWMEM_DEBUG_INSTRUMENT           "Auto-enable guards+quarantine for Debug builds" ON)

if(NEWMEM_DEBUG_INSTRUMENT)
    set(_memory_debug $<CONFIG:Debug>)
else()
    set(_memory_debug FALSE)
endif()

if(NEWMEM_ENABLE_MONITORING)
    target_compile_definitions(InfraNewMem INTERFACE NEWMEM_ENABLE_MONITORING=1)
endif()
if(NEWMEM_ENABLE_FREELIST_PROTECTION)
    target_compile_definitions(InfraNewMem INTERFACE NEWMEM_ENABLE_FREELIST_PROTECTION=1)
endif()
if(NEWMEM_ENABLE_GUARDS)
    target_compile_definitions(InfraNewMem INTERFACE NEWMEM_ENABLE_GUARDS=1)
elseif(NEWMEM_DEBUG_INSTRUMENT)
    target_compile_definitions(InfraNewMem INTERFACE $<$<CONFIG:Debug>:NEWMEM_ENABLE_GUARDS=1>)
endif()
if(NEWMEM_ENABLE_UAF_QUARANTINE)
    target_compile_definitions(InfraNewMem INTERFACE NEWMEM_ENABLE_UAF_QUARANTINE=1)
elseif(NEWMEM_DEBUG_INSTRUMENT)
    target_compile_definitions(InfraNewMem INTERFACE $<$<CONFIG:Debug>:NEWMEM_ENABLE_UAF_QUARANTINE=1>)
endif()

# 全局 new/delete 覆盖: 单独 OBJECT 目标, 需要时显式链接
if(NEWMEM_ENABLE_GLOBAL_NEW)
    add_library(InfraNewMemNewDelete OBJECT facade/new_delete.cpp)
    target_link_libraries(InfraNewMemNewDelete PUBLIC InfraNewMem)
    target_compile_definitions(InfraNewMemNewDelete PUBLIC NEWMEM_ENABLE_GLOBAL_NEW=1)
endif()

if(MSVC)
    target_compile_options(InfraNewMem INTERFACE /W4 /utf-8)
else()
    target_compile_options(InfraNewMem INTERFACE -Wall -Wextra)
endif()
