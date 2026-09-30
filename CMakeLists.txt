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
    find_program(CLANG_TIDY NAMES clang-tidy-18 clang-tidy)
    if(NOT CLANG_TIDY)
        message(FATAL_ERROR "DCP_ENABLE_CLANG_TIDY=ON 需要 clang-tidy 18")
    endif()
    execute_process(COMMAND "${CLANG_TIDY}" --version
        OUTPUT_VARIABLE DCP_CLANG_TIDY_VERSION RESULT_VARIABLE DCP_CLANG_TIDY_STATUS)
    if(NOT DCP_CLANG_TIDY_STATUS EQUAL 0 OR NOT DCP_CLANG_TIDY_VERSION MATCHES "version 18\\.")
        message(FATAL_ERROR "DCP 静态检查要求 LLVM 18，请设置 CLANG_TIDY 为 clang-tidy-18")
    endif()
    execute_process(COMMAND "${CLANG_TIDY}" "--config-file=${CMAKE_SOURCE_DIR}/.clang-tidy" --verify-config
        RESULT_VARIABLE DCP_CLANG_TIDY_CONFIG_STATUS)
    if(NOT DCP_CLANG_TIDY_CONFIG_STATUS EQUAL 0)
        message(FATAL_ERROR "DCP clang-tidy 配置无效")
    endif()
    set(CMAKE_CXX_CLANG_TIDY "${CLANG_TIDY};--config-file=${CMAKE_SOURCE_DIR}/.clang-tidy")
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        execute_process(COMMAND "${CMAKE_CXX_COMPILER}" -print-libgcc-file-name
            OUTPUT_VARIABLE DCP_LIBGCC_PATH OUTPUT_STRIP_TRAILING_WHITESPACE
            RESULT_VARIABLE DCP_LIBGCC_STATUS)
        if(NOT DCP_LIBGCC_STATUS EQUAL 0 OR NOT EXISTS "${DCP_LIBGCC_PATH}")
            message(FATAL_ERROR "无法定位 GCC 标准库，请检查 CMAKE_CXX_COMPILER")
        endif()
        get_filename_component(DCP_GCC_INSTALL_DIR "${DCP_LIBGCC_PATH}" DIRECTORY)
        list(APPEND CMAKE_CXX_CLANG_TIDY
            "--extra-arg-before=--gcc-install-dir=${DCP_GCC_INSTALL_DIR}"
            "--extra-arg=-Wno-unknown-warning-option")
    endif()
    message(STATUS "启用 clang-tidy：${CLANG_TIDY}")
endif()
list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")
include(DcpWarnings)

# 目标架构以 CMake toolchain 解析出的目标系统为权威，支持交叉编译。
set(DCP_PROCESSOR "${CMAKE_SYSTEM_PROCESSOR}")
if(DCP_PROCESSOR STREQUAL "")
    set(DCP_PROCESSOR "${CMAKE_HOST_SYSTEM_PROCESSOR}")
endif()
string(TOLOWER "${DCP_PROCESSOR}" DCP_PROCESSOR_LOWER)
if(DCP_PROCESSOR_LOWER STREQUAL "x86_64" OR DCP_PROCESSOR_LOWER STREQUAL "amd64")
    set(DCP_TARGET_ARCH "x86_64")
elseif(DCP_PROCESSOR_LOWER STREQUAL "aarch64" OR DCP_PROCESSOR_LOWER STREQUAL "arm64")
    set(DCP_TARGET_ARCH "aarch64")
else()
    message(FATAL_ERROR "Unsupported target processor: ${DCP_PROCESSOR}")
endif()

include(DcpDependencies)

message(STATUS "DCP_TARGET_ARCH=${DCP_TARGET_ARCH}")

# 业务代码按模块拆分在 src 子目录下管理。
add_subdirectory(src)

# 提前定义 BUILD_TESTING，使测试构建可加入真实进程插件夹具。
include(CTest)

# 按需构建源码插件，默认不构建；通过 -DDCP_PLUGIN_DIRECTORIES 指定。
#
# 仅支持传统 per-plugin CMakeLists.txt 模式（如 bellhop、demo_model）。
# ZIP 算法包（仅 model_info.json + 预编译算法 .so）不经 CMake 构建，运行时由
# dcp_model_host --model_dir <dir> 直接加载。
#
# 示例:
#   cmake -DDCP_PLUGIN_DIRECTORIES="plugins/bellhop" ..
#   cmake -DDCP_PLUGIN_DIRECTORIES="plugins/bellhop;plugins/demo_model" ..

set(DCP_PLUGIN_DIRECTORIES "" CACHE STRING
    "Semicolon-separated plugin directories to build (e.g. plugins/bellhop;plugins/demo_model)")
set(DCP_E2E_PLUGIN_DIRECTORY "plugins/demo_model")
if(BUILD_TESTING AND NOT DCP_E2E_PLUGIN_DIRECTORY IN_LIST DCP_PLUGIN_DIRECTORIES)
    list(APPEND DCP_PLUGIN_DIRECTORIES "${DCP_E2E_PLUGIN_DIRECTORY}")
    set(DCP_E2E_PLUGIN_AUTOMATIC TRUE)
endif()
foreach(plugin_dir IN LISTS DCP_PLUGIN_DIRECTORIES)
    set(plugin_path "${CMAKE_SOURCE_DIR}/${plugin_dir}")
    # 有 CMakeLists.txt → 传统模式（如 bellhop）
    if(EXISTS "${plugin_path}/CMakeLists.txt")
        message(STATUS "Building plugin (traditional): ${plugin_dir}")
        if(DCP_E2E_PLUGIN_AUTOMATIC AND plugin_dir STREQUAL DCP_E2E_PLUGIN_DIRECTORY)
            # 自动加入的端到端夹具仅在对应测试目标需要时构建。
            add_subdirectory("${plugin_path}" EXCLUDE_FROM_ALL)
        else()
            add_subdirectory("${plugin_path}")
        endif()
    else()
        message(WARNING "Skipping ${plugin_dir}: no CMakeLists.txt found "
                        "(ZIP packages are run via dcp_model_host, not built)")
    endif()
endforeach()

# 检查是否启用了测试构建选项
if(BUILD_TESTING)
    # 保留 CTest 目录，普通构建跳过测试目标。
    add_subdirectory(test EXCLUDE_FROM_ALL)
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
