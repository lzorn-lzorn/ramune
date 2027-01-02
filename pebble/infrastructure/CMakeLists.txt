# infrastructure —— 引擎基础设施模块(平台抽象层).
#
# platform 两层结构:
#   * lowlevel: reality/os/ —— 全部平台实现都收在这里(apple/linux/win32,
#     构建时只编译当前平台目录)与内部共享头; 门面 platform/os.hpp(os 全局
#     单例)聚合暴露全部底层能力;
#   * highlevel: reality/ 其余模块(process / ipc / ...)只含平台无关的
#     接口与逻辑, 经 os.hpp 触达底层; generic_platform.hpp 只依赖 os 单例.
# 公共源(平台无关)直接列入本库.

cmake_minimum_required(VERSION 3.30)

# 公共源(平台无关): uid 工具、进程树与元数据查询、进程采样换算、
# watchdog 工具层(组合 platform 原语)
# (os 单例入口 self() 为 os.hpp 内联实现, 无独立源文件)
add_library(pebble_infrastructure STATIC
    platform/utilities/uid.cpp
    platform/reality/process/process_tree.cpp
    platform/reality/process/process_info.cpp
    platform/reality/process/sampling.cpp
    watchdog/watchdog.cpp
)

add_library(pebble::infrastructure ALIAS pebble_infrastructure)

# 两个 include 根:
#   * ${CMAKE_SOURCE_DIR}            支持 <pebble/infrastructure/...>
#   * ${CMAKE_CURRENT_SOURCE_DIR}/.. 支持 <infrastructure/...>(与 foundation 一致)
target_include_directories(pebble_infrastructure PUBLIC
    "${CMAKE_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/.."
)
target_compile_features(pebble_infrastructure PUBLIC cxx_std_23)
target_link_libraries(pebble_infrastructure PUBLIC pebble::foundation)

if(APPLE)
    # os 底层单例的原生 uid 生成(CFUUID)依赖 CoreFoundation
    target_link_libraries(pebble_infrastructure PRIVATE "-framework CoreFoundation")
endif()

# 当前平台目录: 只编译该目录下的实现文件
if(WIN32)
    set(PEBBLE_PLATFORM_DIR win32)
elseif(APPLE)
    set(PEBBLE_PLATFORM_DIR apple)
elseif(UNIX)
    set(PEBBLE_PLATFORM_DIR linux)
else()
    message(FATAL_ERROR "pebble_infrastructure: 不支持的平台")
endif()

# 全部平台实现集中在 reality/os/<平台>/ 单一目录
target_sources(pebble_infrastructure PRIVATE
    platform/reality/os/${PEBBLE_PLATFORM_DIR}/os_backend.cpp
    platform/reality/os/${PEBBLE_PLATFORM_DIR}/process.cpp
    platform/reality/os/${PEBBLE_PLATFORM_DIR}/pipe.cpp
    platform/reality/os/${PEBBLE_PLATFORM_DIR}/process_info.cpp
    platform/reality/os/${PEBBLE_PLATFORM_DIR}/sampling.cpp
    platform/reality/os/${PEBBLE_PLATFORM_DIR}/ipc.cpp
    platform/reality/os/${PEBBLE_PLATFORM_DIR}/shared_file_mapping.cpp
)
