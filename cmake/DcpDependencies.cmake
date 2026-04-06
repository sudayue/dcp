# 创建依赖导入目标。
# 依赖库由 DcpThirdParty.cmake 预先配置，本文件仅创建 CMake 目标。

cmake_minimum_required(VERSION 3.16)

# ========== Protobuf ==========
if(NOT TARGET protobuf::libprotobuf)
    add_library(protobuf::libprotobuf SHARED IMPORTED GLOBAL)
    set_target_properties(protobuf::libprotobuf PROPERTIES
        IMPORTED_LOCATION "${Protobuf_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${Protobuf_INCLUDE_DIR}"
    )
endif()

# protoc 版本兼容性
set(DCP_PROTOC_EXTRA_ARGS "")
# Ubuntu 22.04 ships protoc 3.12; proto3 `optional` needs this until protobuf >= 3.15.
# 检测 protoc 版本（如果可用）
if(EXISTS "/usr/bin/protoc")
    execute_process(
        COMMAND /usr/bin/protoc --version
        OUTPUT_VARIABLE _PROTOC_VERSION_OUTPUT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(_PROTOC_VERSION_OUTPUT MATCHES "libprotoc ([0-9]+\\.[0-9]+)")
        set(_PROTOC_VERSION "${CMAKE_MATCH_1}")
        if(_PROTOC_VERSION VERSION_LESS "3.15.0")
            list(APPEND DCP_PROTOC_EXTRA_ARGS "--experimental_allow_proto3_optional")
        endif()
    endif()
endif()

set(DCP_PROTOC_EXECUTABLE "/usr/bin/protoc")
if(NOT EXISTS "${DCP_PROTOC_EXECUTABLE}")
    message(FATAL_ERROR "protoc not found at /usr/bin/protoc; install protobuf-compiler")
endif()

# ========== gflags ==========
if(NOT TARGET gflags)
    add_library(gflags SHARED IMPORTED GLOBAL)
    set_target_properties(gflags PROPERTIES
        IMPORTED_LOCATION "${GFLAGS_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${GFLAGS_INCLUDE_DIR}"
    )
endif()

# ========== OpenSSL ==========
if(NOT TARGET OpenSSL::SSL)
    add_library(OpenSSL::SSL SHARED IMPORTED GLOBAL)
    set_target_properties(OpenSSL::SSL PROPERTIES
        IMPORTED_LOCATION "${OPENSSL_SSL_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${OPENSSL_INCLUDE_DIR}"
    )
endif()
if(NOT TARGET OpenSSL::Crypto)
    add_library(OpenSSL::Crypto SHARED IMPORTED GLOBAL)
    set_target_properties(OpenSSL::Crypto PROPERTIES
        IMPORTED_LOCATION "${OPENSSL_CRYPTO_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${OPENSSL_INCLUDE_DIR}"
    )
endif()
find_package(gflags REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(ZLIB REQUIRED)
find_package(yaml-cpp REQUIRED)
find_package(brpc REQUIRED)
find_path(DCP_YAML_CPP_INCLUDE_DIR NAMES yaml-cpp/yaml.h REQUIRED)

set(DCP_PROTOC_EXECUTABLE "${Protobuf_PROTOC_EXECUTABLE}")
if(NOT DCP_PROTOC_EXECUTABLE)
    message(FATAL_ERROR "Protobuf_PROTOC_EXECUTABLE not set; install protobuf-compiler")
endif()

# ========== yaml-cpp ==========
if(NOT TARGET yaml-cpp)
    add_library(yaml-cpp SHARED IMPORTED GLOBAL)
    set_target_properties(yaml-cpp PROPERTIES
        IMPORTED_LOCATION "${YAML_CPP_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${YAML_CPP_INCLUDE_DIR}"
    )
endif()

add_library(dcp_external_includes INTERFACE)
target_include_directories(dcp_external_includes SYSTEM INTERFACE
    ${Protobuf_INCLUDE_DIR}
    ${BRPC_INCLUDE_DIR}
    ${YAML_CPP_INCLUDE_DIR}
)

# ========== RPATH 配置 ==========
set(CMAKE_SKIP_BUILD_RPATH FALSE)
set(CMAKE_INSTALL_RPATH "$ORIGIN/../lib:$ORIGIN/lib")
set(CMAKE_BUILD_WITH_INSTALL_RPATH FALSE)
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH TRUE)

message(STATUS "DCP_PROTOC_EXECUTABLE=${DCP_PROTOC_EXECUTABLE}")
