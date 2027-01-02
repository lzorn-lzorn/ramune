cmake_minimum_required(VERSION 3.30)
project(pebble LANGUAGES CXX)

function(resolve_dep dep_target dep_package)
    if(TARGET ${dep_target})
        message(STATUS "${dep_package}: reusing existing target")
        return()
    endif()

    if(ENABLE_BUILD_DEPS_SRC)
        set(_src "${ENABLE_BUILD_DEPS_SRC}/${dep_package}")
        if(NOT EXISTS "${_src}/CMakeLists.txt")
            message(FATAL_ERROR "Bundled dependency '${dep_package}' not found at ${_src}")
        endif()
        message(STATUS "${dep_package}: building from ${_src}")
        # ${_src} 是源码目录
        # ${CMAKE_BINARY_DIR}/_deps/${dep_package}-build 是 build 目录下的 _deps/{dep_package}-build 的构建目录
        add_subdirectory("${_src}" "${CMAKE_BINARY_DIR}/_deps/${dep_package}-build")
    else()
        message(STATUS "${dep_package}: find_package")
        find_package(${dep_package} REQUIRED)
    endif()

    if(NOT TARGET ${dep_target})
        message(FATAL_ERROR "Dependency '${dep_package}' did not provide target ${dep_target}")
    endif()
endfunction()

# 用于导入依赖
# resolve_dep(demo::demo demo)

add_subdirectory(foundation)
add_subdirectory(infrastructure)

add_library(pebble INTERFACE)
target_include_directories(pebble INTERFACE "${CMAKE_SOURCE_DIR}")
target_link_libraries(pebble INTERFACE pebble::foundation pebble::infrastructure)

# 导出公共头文件目录, 使链接 pebble 的目标可以直接 include
target_include_directories(pebble INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")