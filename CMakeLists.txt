cmake_minimum_required(VERSION 3.20)
project(pebble_sandbox LANGUAGES CXX)

# ---- 全局编译规则 ----
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# 未指定 build type 时默认 Debug
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "" FORCE)
endif()

# 是否开启测试环境
option(ENABLE_BUILD_SANDBOX "Build sandbox test/example environment" ON)
# 外部库是否随着源码一起编译
option(ENABLE_BUILD_DEPS_SRC "Build external deps with source codes instead of find_package" ON)

if (ENABLE_BUILD_DEPS_SRC)
    set(BUILD_DEPS_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external")
else ()
    set(BUILD_DEPS_SRC_DIR "")
endif ()

add_subdirectory(pebble)

if(PEBBLE_BUILD_SANDBOX)
    add_subdirectory(sandbox)
endif()