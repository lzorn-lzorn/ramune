cmake_minimum_required(VERSION 3.30)

file(GLOB_RECURSE FOUNDATION_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp"
)
file(GLOB_RECURSE FOUNDATION_INCLUDES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/*.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/*.h"
)

# memory 是独立 header-only 子系统(自带 CMakeLists/InfraNewMem 目标, 编译开关
# 按 per-TU 下发), 其 opt-in 全局 new 覆盖 TU 不得并入 foundation 聚合库。
list(FILTER FOUNDATION_SOURCES EXCLUDE REGEX "/memory/")
list(FILTER FOUNDATION_INCLUDES EXCLUDE REGEX "/memory/")

if(FOUNDATION_SOURCES)
    # 有实现文件: 编译成静态库
    add_library(pebble_foundation STATIC ${FOUNDATION_SOURCES})
else()
    # 纯头文件阶段: 先用 INTERFACE 占位
    # (CMake 4.x 不允许没有源文件的 STATIC 库, 之前踩过这个坑)
    add_library(pebble_foundation INTERFACE ${FOUNDATION_INCLUDES})
endif()

# 命名空间别名, 供 pebble::foundation 形式使用
add_library(pebble::foundation ALIAS pebble_foundation)

if(FOUNDATION_SOURCES)
    target_include_directories(pebble_foundation PUBLIC "${CMAKE_SOURCE_DIR}")
    target_compile_features(pebble_foundation PUBLIC cxx_std_23)
else()
    target_include_directories(pebble_foundation INTERFACE "${CMAKE_SOURCE_DIR}")
    target_compile_features(pebble_foundation INTERFACE cxx_std_23)
endif()

# foundation 的外部依赖都挂在这里, PUBLIC 会自动传给使用方
# target_link_libraries(pebble_foundation PUBLIC ...)