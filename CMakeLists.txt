cmake_minimum_required(VERSION 3.20)
project(pebble_sandbox LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# 未指定 build type 时默认 Debug
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "" FORCE)
endif()

# 是否开启沙箱环境
option(ENABLE_BUILD_SANDBOX "Build sandbox test/example environment" ON)
# 外部库是否随着源码一起编译
option(ENABLE_BUILD_DEPS_SRC "Build external deps with source codes instead of find_package" ON)
# CTest 自带的选项
# cmake -S . -B cmake-build-debug -DBUILD_TESTING=OFF
option(BUILD_TESTING "Build the testing tree." ON)

# TODO: 是否启用 C++20 的模块, 但是对于不支持的编译器版本会自动失效
option(ENABLE_MODULES "Build modules in C++20" ON)

if (ENABLE_BUILD_DEPS_SRC)
    set(BUILD_DEPS_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external")
else ()
    set(BUILD_DEPS_SRC_DIR "")
endif ()

add_subdirectory(pebble)

if(ENABLE_BUILD_SANDBOX)
    add_subdirectory(sandbox)
endif()

include(CTest)
include(cmake/test_helper.cmake)

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

