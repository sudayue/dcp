cmake_minimum_required(VERSION 3.16)
project(dcp LANGUAGES CXX)

# 项目统一使用 C++17。
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# 严格告警策略：
# 1) 默认开启常见告警
# 2) 默认将告警升级为错误，防止问题在后续阶段累积
option(DCP_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)

# GCC 13+ 兼容性处理
# protobuf 3.21.12 与 GCC 13 存在兼容性问题，需要添加特定编译定义
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL "13")
    message(STATUS "GCC ${CMAKE_CXX_COMPILER_VERSION} detected, adding compatibility flags for protobuf/brpc")
    # 禁用一些在 GCC 13 下与 protobuf 冲突的优化和检查
    add_compile_definitions(_GLIBCXX_USE_CXX11_ABI=1)
    # 移除 -Werror，使用 -Wno-error 替代
    set(DCP_WARNINGS_AS_ERRORS OFF)
endif()

# 覆盖率配置选项
# 启用后添加 --coverage 编译选项，配合 gcov/lcov 生成覆盖率报告
option(ENABLE_COVERAGE "Enable code coverage reporting" OFF)
if(ENABLE_COVERAGE)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        add_compile_options(--coverage -fprofile-arcs -ftest-coverage)
        add_link_options(--coverage)
        message(STATUS "Code coverage enabled")
    else()
        message(WARNING "Code coverage only supported with GCC/Clang")
    endif()
endif()
if(MSVC)
    add_compile_options(/W4)
    if(DCP_WARNINGS_AS_ERRORS)
        add_compile_options(/WX)
    endif()
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wall -Wextra -Wpedantic)
    if(DCP_WARNINGS_AS_ERRORS)
        add_compile_options(-Werror)
    endif()
endif()

# 优先通过 uname -m 获取当前机器架构。
execute_process(
    COMMAND uname -m
    OUTPUT_VARIABLE DCP_UNAME_ARCH
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)

# 极端情况下 uname 不可用，则退回到 CMAKE_SYSTEM_PROCESSOR。
if(DCP_UNAME_ARCH STREQUAL "")
    set(DCP_UNAME_ARCH "${CMAKE_SYSTEM_PROCESSOR}")
endif()

# 统一将系统架构映射为项目内部目录名。
string(TOLOWER "${DCP_UNAME_ARCH}" DCP_UNAME_ARCH_LOWER)
if(DCP_UNAME_ARCH_LOWER STREQUAL "x86_64" OR DCP_UNAME_ARCH_LOWER STREQUAL "amd64")
    set(DCP_TARGET_ARCH "x86_64")
elseif(DCP_UNAME_ARCH_LOWER STREQUAL "aarch64" OR DCP_UNAME_ARCH_LOWER STREQUAL "arm64")
    set(DCP_TARGET_ARCH "aarch64")
else()
    message(FATAL_ERROR "Unsupported arch from uname -m: ${DCP_UNAME_ARCH}")
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")
include(DcpDependencies)

message(STATUS "DCP_TARGET_ARCH=${DCP_TARGET_ARCH}")

# Plugin SDK — header-only target (dcp::plugin_sdk), available before anything else.
add_subdirectory(sdk/dcp_plugin_sdk)

# 业务代码按模块拆分在 src 子目录下管理。
add_subdirectory(src)

# 按需构建插件，默认不构建；通过 -DDCP_PLUGIN_DIRECTORIES 指定。
# 示例: cmake -DDCP_PLUGIN_DIRECTORIES="plugins/bellhop;plugins/Ram_linux_lib_ZHC/dcp_plugin" ..
set(DCP_PLUGIN_DIRECTORIES "" CACHE STRING
    "Semicolon-separated plugin directories to build (e.g. plugins/bellhop)")
foreach(plugin_dir IN LISTS DCP_PLUGIN_DIRECTORIES)
    if(EXISTS "${CMAKE_SOURCE_DIR}/${plugin_dir}/CMakeLists.txt")
        message(STATUS "Building plugin: ${plugin_dir}")
        add_subdirectory(${plugin_dir})
    else()
        message(WARNING "Plugin CMakeLists.txt not found: ${plugin_dir}")
    endif()
endforeach()

# 包含 CTest 模块，用于支持 CTest 测试
include(CTest)
# 检查是否启用了测试构建选项
if(BUILD_TESTING)
    add_subdirectory(test)
endif()
