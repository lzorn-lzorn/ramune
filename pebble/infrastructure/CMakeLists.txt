# infrastructure —— 引擎基础设施模块(平台抽象层).
#
# 平台实现按目录自包含: os/win32、os/apple、os/linux, 构建时只把
# 当前平台目录内的源文件纳入编译单元, 其余平台的代码完全不参与构建.
# 公共源(平台无关)直接列入本库.

cmake_minimum_required(VERSION 3.30)

# 公共源(平台无关): uid 与 watchdog 工具层(后者组合 platform 原语)
add_library(pebble_infrastructure STATIC
    platform/utilities/uid.cpp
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

# 当前平台目录: 只链接该目录下的实现文件
if(WIN32)
    set(PEBBLE_PLATFORM_DIR win32)
elseif(APPLE)
    set(PEBBLE_PLATFORM_DIR apple)
elseif(UNIX)
    set(PEBBLE_PLATFORM_DIR linux)
else()
    message(FATAL_ERROR "pebble_infrastructure: 不支持的平台")
endif()

target_sources(pebble_infrastructure PRIVATE
    platform/os/${PEBBLE_PLATFORM_DIR}/process.cpp
    platform/os/${PEBBLE_PLATFORM_DIR}/pipe.cpp
    platform/os/${PEBBLE_PLATFORM_DIR}/shared_file_mapping.cpp
    platform/os/${PEBBLE_PLATFORM_DIR}/ipc.cpp
    platform/os/${PEBBLE_PLATFORM_DIR}/os_backend.cpp
)
