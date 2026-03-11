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
# 这样在脚本未显式传参时，CMake 也能独立完成架构判断。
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

# third_party 新目录布局：
# - 头文件统一放在 third_party/include
# - 库文件放在 third_party/lib/<arch>/brpc
set(DCP_THIRD_PARTY_ROOT "${CMAKE_SOURCE_DIR}/third_party")
set(DCP_THIRD_PARTY_INCLUDE "${DCP_THIRD_PARTY_ROOT}/include")
set(DCP_THIRD_PARTY_LIB_ARCH "${DCP_THIRD_PARTY_ROOT}/lib/${DCP_TARGET_ARCH}")
set(DCP_THIRD_PARTY_LIB "${DCP_THIRD_PARTY_LIB_ARCH}/brpc")

set(DCP_BRPC_HEADER "${DCP_THIRD_PARTY_INCLUDE}/brpc/server.h")
set(DCP_BRPC_STATIC_LIB "${DCP_THIRD_PARTY_LIB}/libbrpc.a")
set(DCP_BRPC_SHARED_LIB "${DCP_THIRD_PARTY_LIB}/libbrpc.so")

# 在配置阶段尽早失败，避免编译阶段才暴露路径问题。
if(NOT EXISTS "${DCP_THIRD_PARTY_INCLUDE}")
    message(FATAL_ERROR "[Task2] Missing include dir: ${DCP_THIRD_PARTY_INCLUDE}")
endif()

if(NOT EXISTS "${DCP_THIRD_PARTY_LIB_ARCH}")
    message(FATAL_ERROR "[Task2] Missing arch lib dir: ${DCP_THIRD_PARTY_LIB_ARCH}")
endif()

if(NOT EXISTS "${DCP_THIRD_PARTY_LIB}")
    message(FATAL_ERROR "[Task2] Missing brpc lib dir: ${DCP_THIRD_PARTY_LIB}")
endif()

# 除目录存在外，还要校验关键头文件与库文件是否齐备。
if(NOT EXISTS "${DCP_BRPC_HEADER}")
    message(FATAL_ERROR
        "[Task2] Missing brpc header for arch=${DCP_TARGET_ARCH}: ${DCP_BRPC_HEADER}")
endif()

if(NOT EXISTS "${DCP_BRPC_STATIC_LIB}" AND NOT EXISTS "${DCP_BRPC_SHARED_LIB}")
    message(FATAL_ERROR
        "[Task2] Missing libbrpc for arch=${DCP_TARGET_ARCH}: "
        "expect one of ${DCP_BRPC_STATIC_LIB} or ${DCP_BRPC_SHARED_LIB}")
endif()

# 优先使用动态库，减少静态链接时的三方符号依赖复杂度。
if(EXISTS "${DCP_BRPC_SHARED_LIB}")
    set(DCP_BRPC_LIB "${DCP_BRPC_SHARED_LIB}")
else()
    set(DCP_BRPC_LIB "${DCP_BRPC_STATIC_LIB}")
endif()

# yaml-cpp 配置（必需）
set(DCP_YAMLCPP_HEADER "${DCP_THIRD_PARTY_INCLUDE}/yaml-cpp/yaml.h")
set(DCP_YAMLCPP_STATIC_LIB "${DCP_THIRD_PARTY_LIB_ARCH}/yaml-cpp/libyaml-cpp.a")
set(DCP_YAMLCPP_SHARED_LIB "${DCP_THIRD_PARTY_LIB_ARCH}/yaml-cpp/libyaml-cpp.so")

if(NOT EXISTS "${DCP_YAMLCPP_HEADER}")
    message(FATAL_ERROR "yaml-cpp not found at ${DCP_YAMLCPP_HEADER}, YAML config loading is required")
endif()

# 优先使用动态库
if(EXISTS "${DCP_YAMLCPP_SHARED_LIB}")
    set(DCP_YAMLCPP_LIB "${DCP_YAMLCPP_SHARED_LIB}")
else()
    set(DCP_YAMLCPP_LIB "${DCP_YAMLCPP_STATIC_LIB}")
endif()
message(STATUS "yaml-cpp found at ${DCP_YAMLCPP_HEADER}")

message(STATUS "DCP_TARGET_ARCH=${DCP_TARGET_ARCH}")
message(STATUS "DCP_THIRD_PARTY_ROOT=${DCP_THIRD_PARTY_ROOT}")
message(STATUS "DCP_THIRD_PARTY_LIB=${DCP_THIRD_PARTY_LIB}")

# gflags 用于 ManagerMain/WorkerMain 命令行参数解析
find_package(gflags REQUIRED)

# 业务代码按模块拆分在 src 子目录下管理。
add_subdirectory(src)

# 包含 CTest 模块，用于支持 CTest 测试
include(CTest)
# 检查是否启用了测试构建选项
if(BUILD_TESTING)
    # 如果启用了测试构建，则添加 test 子目录
    # 这通常意味着会包含测试相关的源文件和测试用例
    add_subdirectory(test)
endif()
