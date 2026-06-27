cmake_minimum_required(VERSION 3.16)

# 从根目录 VERSION 文件读取版本号，作为项目唯一版本定义
file(READ "${CMAKE_SOURCE_DIR}/VERSION" DCP_VERSION)
string(STRIP "${DCP_VERSION}" DCP_VERSION)
project(dcp VERSION ${DCP_VERSION} LANGUAGES CXX)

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

# clang-tidy 静态分析选项
# 启用后编译过程中运行 clang-tidy 检查
option(DCP_ENABLE_CLANG_TIDY "Run clang-tidy during build" OFF)
if(DCP_ENABLE_CLANG_TIDY)
    find_program(CLANG_TIDY clang-tidy)
    if(CLANG_TIDY)
        set(CMAKE_CXX_CLANG_TIDY "${CLANG_TIDY};--config-file=${CMAKE_SOURCE_DIR}/.clang-tidy")
        message(STATUS "clang-tidy enabled: ${CLANG_TIDY}")
    else()
        message(WARNING "DCP_ENABLE_CLANG_TIDY=ON but clang-tidy not found")
    endif()
endif()
if(MSVC)
    add_compile_options(/W4)
    if(DCP_WARNINGS_AS_ERRORS)
        add_compile_options(/WX)
    endif()
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wall -Wextra -Wpedantic -Wno-aligned-new)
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
#
# 无需创建 dcp_plugin/CMakeLists.txt — 有 model_info.json 的目录会被自动配置。
# 构建模式自动检测：有预编译 lib/<algo>.so → 真实模式，无 → 自动 mock。
# 使用 -DDCP_PLUGIN_USE_MOCK=ON 强制 mock（如 ARM64 库在 x86_64 上开发时）。
#
# 示例:
#   cmake -DDCP_PLUGIN_DIRECTORIES="plugins/demo_model" ..          # 自动 mock（无预编译库）
#   cmake -DDCP_PLUGIN_DIRECTORIES="plugins/Ram_linux_lib_ZHC" ..   # 真实模式（ARM64）
#   cmake -DDCP_PLUGIN_DIRECTORIES="plugins/Ram_linux_lib_ZHC" -DDCP_PLUGIN_USE_MOCK=ON ..  # 强制mock
include(${PROJECT_SOURCE_DIR}/cmake/dcp_plugin_helpers.cmake)
option(DCP_PLUGIN_USE_MOCK "Force mock mode even if prebuilt library exists (e.g. cross-arch dev)" OFF)

set(DCP_PLUGIN_DIRECTORIES "" CACHE STRING
    "Semicolon-separated plugin directories to build (e.g. plugins/bellhop;plugins/demo_model)")
foreach(plugin_dir IN LISTS DCP_PLUGIN_DIRECTORIES)
    set(plugin_path "${CMAKE_SOURCE_DIR}/${plugin_dir}")
    # 有 CMakeLists.txt → 传统模式（如 bellhop）
    if(EXISTS "${plugin_path}/CMakeLists.txt")
        message(STATUS "Building plugin (traditional): ${plugin_dir}")
        add_subdirectory("${plugin_path}")
    # 有 model_info.json → 自动配置（无感扩展，零 DCP 文件）
    elseif(EXISTS "${plugin_path}/model_info.json")
        if(DCP_PLUGIN_USE_MOCK)
            dcp_configure_plugin(ROOT "${plugin_path}" MOCK)
        else()
            dcp_configure_plugin(ROOT "${plugin_path}")
        endif()
    else()
        message(WARNING "Skipping ${plugin_dir}: no CMakeLists.txt or model_info.json found")
    endif()
endforeach()

# 包含 CTest 模块，用于支持 CTest 测试
include(CTest)
# 检查是否启用了测试构建选项
if(BUILD_TESTING)
    add_subdirectory(test)
endif()

# 覆盖率报告目标（需先 cmake -DENABLE_COVERAGE=ON 编译并运行测试）
if(ENABLE_COVERAGE AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    find_program(LCOV lcov)
    find_program(GENHTML genhtml)
    if(LCOV AND GENHTML)
        add_custom_target(coverage-report
            COMMAND ${LCOV} --capture --directory . --output-file coverage.info --rc lcov_branch_coverage=1
            COMMAND ${LCOV} --remove coverage.info '/usr/*' '*/test/*' '*/third_party/*' '*/build/*' --output-file filtered.info --rc lcov_branch_coverage=1
            COMMAND ${GENHTML} filtered.info --output-directory coverage_report --branch-coverage --title "DCP Coverage Report"
            COMMAND ${CMAKE_COMMAND} -E echo "Coverage report generated: ${CMAKE_BINARY_DIR}/coverage_report/index.html"
            WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
            COMMENT "Generating code coverage report..."
        )
        message(STATUS "Coverage report target available: cmake --build . --target coverage-report")
    else()
        message(WARNING "lcov/genhtml not found; coverage-report target disabled")
    endif()
endif()
