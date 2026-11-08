# DCP 依赖配置：通过 Conan CMakeDeps/CMakeToolchain 解析依赖并创建导入目标
# 在根 CMakeLists.txt 中 include 本文件（需已定义 DCP_TARGET_ARCH）。
#
# 依赖后端统一为 Conan 2：
#   - CMakeDeps      生成 find_package(CONFIG) 所需的 *-config.cmake
#   - CMakeToolchain 生成 conan_toolchain.cmake（传递 include/lib 路径给 CMake）
#   - VirtualRunEnv  生成 conanrun.sh（设置 LD_LIBRARY_PATH，供开发启动脚本使用）
#   - VirtualBuildEnv 生成 conanbuild.sh（设置 PATH 以找到 protoc 等构建工具）
# 依赖声明见 conanfile.py，brpc 自建 recipe 见 conan/recipes/brpc/。

cmake_minimum_required(VERSION 3.16)

# ========== 后端 ==========
option(DCP_USE_CONAN "Resolve deps via Conan CMakeDeps/CMakeToolchain" ON)

if(NOT DCP_USE_CONAN)
    message(FATAL_ERROR "DCP 仅支持 Conan 依赖后端，请勿关闭 DCP_USE_CONAN。"
                        "构建前需先 conan install，详见 scripts/build.sh。")
endif()

message(STATUS "DCP_USE_CONAN=ON")

# Conan CMakeDeps 为每个依赖生成 *-config.cmake，目标名：
#   protobuf::libprotobuf, OpenSSL::SSL, OpenSSL::Crypto, brpc::brpc,
#   gflags::gflags, yaml-cpp::yaml-cpp, leveldb::leveldb, ZLIB::ZLIB,
#   nlohmann_json::nlohmann_json, spdlog::spdlog
find_package(protobuf CONFIG REQUIRED)
find_package(gflags CONFIG REQUIRED)
find_package(OpenSSL CONFIG REQUIRED)
find_package(yaml-cpp CONFIG REQUIRED)
find_package(leveldb CONFIG REQUIRED)
find_package(ZLIB CONFIG REQUIRED)
find_package(brpc CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(tinycbor CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(SQLite3 CONFIG REQUIRED)
find_package(stduuid CONFIG REQUIRED)
find_package(Eigen3 CONFIG REQUIRED)

# 原核继续使用 C++17；共享 JSON 对象统一使用同一功能面，避免比较/ranges 随消费者标准变化。
set_property(TARGET nlohmann_json::nlohmann_json APPEND PROPERTY INTERFACE_COMPILE_DEFINITIONS
    JSON_HAS_CPP_11=1 JSON_HAS_CPP_14=1 JSON_HAS_CPP_17=1
    JSON_HAS_THREE_WAY_COMPARISON=0 JSON_HAS_RANGES=0)

# Conan 的导入脚本允许沿用外部 protoc 缓存；DCP 必须使用当前运行库同包的生成器。
string(TOUPPER "${CMAKE_BUILD_TYPE}" DCP_BUILD_TYPE_UPPER)
set(DCP_PROTOBUF_PACKAGE_DIR "${protobuf_PACKAGE_FOLDER_${DCP_BUILD_TYPE_UPPER}}")
if(NOT DCP_PROTOBUF_PACKAGE_DIR)
    message(FATAL_ERROR "未从 CMakeDeps 获取当前 protobuf 包目录")
endif()
set(DCP_PROTOC_PACKAGE_PATH "${DCP_PROTOBUF_PACKAGE_DIR}/bin/protoc${CMAKE_EXECUTABLE_SUFFIX}")
if(NOT EXISTS "${DCP_PROTOC_PACKAGE_PATH}")
    message(FATAL_ERROR "当前 Conan protobuf 包缺少 protoc：${DCP_PROTOC_PACKAGE_PATH}")
endif()
set_property(TARGET protobuf::protoc PROPERTY IMPORTED_LOCATION "${DCP_PROTOC_PACKAGE_PATH}")
set(Protobuf_PROTOC_EXECUTABLE "${DCP_PROTOC_PACKAGE_PATH}" CACHE FILEPATH "当前 Conan protobuf 的 protoc" FORCE)

# 协议生成仍通过 protobuf::protoc 目标获取工具路径。
set(DCP_PROTOC_EXECUTABLE "$<TARGET_FILE:protobuf::protoc>")
# protobuf 6.33.5（protoc 33.5）原生支持 proto3 optional，无需实验开关。
set(DCP_PROTOC_EXTRA_ARGS "")

# ========== sqlite3 CLI（运维工具） ==========
# ConanCenter sqlite3 recipe 默认 build_executable=True，包内含受控 sqlite3 CLI
# （<pkg>/bin/sqlite3）。复制到构建树 tools/，也随平台组件交付用于生产查询。
# CLI 动态链接 libsqlite3.so，开发环境复制到 tools/ 同目录；
# 安装环境给原生 tools/sqlite3 写入相对 RPATH，复用 lib/ 中唯一的 SQLite 运行库。
set(DCP_SQLITE3_PACKAGE_FOLDER "${sqlite3_PACKAGE_FOLDER_${DCP_BUILD_TYPE_UPPER}}")
if(NOT DCP_SQLITE3_PACKAGE_FOLDER)
    message(FATAL_ERROR "未从 CMakeDeps 获取 sqlite3 包目录（sqlite3_PACKAGE_FOLDER_${DCP_BUILD_TYPE_UPPER}）")
endif()
if(NOT EXISTS "${DCP_SQLITE3_PACKAGE_FOLDER}/bin/sqlite3")
    message(FATAL_ERROR "Conan sqlite3 包未产出 CLI（需 recipe 默认 build_executable=True）: "
                        "${DCP_SQLITE3_PACKAGE_FOLDER}/bin/sqlite3")
endif()
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/tools")
file(COPY "${DCP_SQLITE3_PACKAGE_FOLDER}/bin/sqlite3" DESTINATION "${CMAKE_BINARY_DIR}/tools")
file(GLOB DCP_SQLITE3_RUNTIME_LIBS "${DCP_SQLITE3_PACKAGE_FOLDER}/lib/libsqlite3.so*")
if(NOT DCP_SQLITE3_RUNTIME_LIBS)
    message(FATAL_ERROR "Conan sqlite3 包缺少共享库 libsqlite3.so: ${DCP_SQLITE3_PACKAGE_FOLDER}/lib")
endif()
file(COPY ${DCP_SQLITE3_RUNTIME_LIBS} DESTINATION "${CMAKE_BINARY_DIR}/tools")
set(DCP_SQLITE3_CLI "${CMAKE_BINARY_DIR}/tools/sqlite3")
message(STATUS "DCP_SQLITE3_CLI=${DCP_SQLITE3_CLI}")

# ========== dcp:: 别名 ==========
# CMakeDeps 生成的 target 名称：
#   protobuf::libprotobuf
#   gflags::gflags          （CMake ≥3.11 可别名 IMPORTED target）
#   yaml-cpp::yaml-cpp
#   OpenSSL::SSL/Crypto
#   brpc::brpc
# Conan 2.29.1 的 CMakeDeps 自动将 IMPORTED 目标标记为 IMPORTED_GLOBAL，dcp:: 别名
# 可直接创建并跨子目录引用。勿手动 set_target_properties IMPORTED_GLOBAL：在 CMake 3.16
# 下会破坏部分目标的 INTERFACE_INCLUDE_DIRECTORIES 传递。
add_library(dcp::gflags ALIAS gflags::gflags)
add_library(dcp::brpc ALIAS brpc::brpc)
add_library(dcp::yaml_cpp ALIAS yaml-cpp::yaml-cpp)
add_library(dcp::spdlog ALIAS spdlog::spdlog)

# ========== RPATH 配置 ==========
set(CMAKE_SKIP_BUILD_RPATH FALSE)
set(CMAKE_INSTALL_RPATH "$ORIGIN/../lib:$ORIGIN/lib")
set(CMAKE_BUILD_WITH_INSTALL_RPATH FALSE)
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH TRUE)

# 开发构建的 RPATH 由 CMake 根据已链接的 Conan 导入目标自动生成。
# 强制使用 DT_RPATH（而非现代链接器默认的 DT_RUNPATH）：DT_RUNPATH 不传递给
# 传递依赖，而 Conan 构建的 libbrpc.so 自身无 RUNPATH，其 NEEDED
# （libgflags/libleveldb/libssl/libcrypto）需通过可执行文件的 RPATH 解析。
# --disable-new-dtags 让链接器生成 DT_RPATH，使可执行文件的 RPATH 覆盖整棵依赖树。
# 这也避免向 LD_LIBRARY_PATH 注入 Conan 的 openssl 3.0.14（低于系统 ctest/libcurl
# 所需的 ≥3.2.0 符号，注入会打坏 ctest 自身加载）。
add_link_options("-Wl,--disable-new-dtags")

message(STATUS "DCP_PROTOC_EXECUTABLE=${DCP_PROTOC_EXECUTABLE}")
