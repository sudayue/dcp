# DCP 依赖配置：查找库并创建导入目标
# 在根 CMakeLists.txt 中 include 本文件（需已定义 DCP_TARGET_ARCH）。

cmake_minimum_required(VERSION 3.16)

# ========== third_party 路径配置 ==========
set(DCP_THIRD_PARTY_ROOT "${CMAKE_SOURCE_DIR}/third_party")
set(DCP_THIRD_PARTY_LIBDIR "${DCP_THIRD_PARTY_ROOT}/libs/${DCP_TARGET_ARCH}")

option(DCP_USE_THIRD_PARTY "Use headers/libs under third_party for local builds" ON)

if(NOT EXISTS "${DCP_THIRD_PARTY_LIBDIR}")
    set(DCP_USE_THIRD_PARTY OFF CACHE BOOL
        "Use third_party tree (auto-off: third_party/libs/${DCP_TARGET_ARCH} missing)" FORCE)
    message(STATUS "DCP_USE_THIRD_PARTY=OFF (no ${DCP_THIRD_PARTY_LIBDIR})")
endif()

if(DCP_USE_THIRD_PARTY)
    message(STATUS "DCP_USE_THIRD_PARTY=ON root=${DCP_THIRD_PARTY_ROOT} libdir=${DCP_THIRD_PARTY_LIBDIR}")
    list(PREPEND CMAKE_PREFIX_PATH "${DCP_THIRD_PARTY_ROOT}")

    set(_dcp_tp_subdirs gflag openssl protobuf zlib leveldb brpc yaml-cpp)
    foreach(_s IN LISTS _dcp_tp_subdirs)
        set(_p "${DCP_THIRD_PARTY_LIBDIR}/${_s}")
        if(EXISTS "${_p}")
            list(PREPEND CMAKE_PREFIX_PATH "${_p}")
            list(APPEND CMAKE_BUILD_RPATH "${_p}")
        endif()
    endforeach()

    # ========== 查找各依赖库 ==========

    # 宏：模板化第三方库查找
    # _name: 库名（用于变量名前缀，如 Protobuf）
    # _libdir: third_party/libs/<arch> 下的子目录名
    # _libnames: find_library 搜索的库文件名列表
    # _include_hint: third_party/include 下检测存在的子目录名（可选）
    macro(dcp_find_third_party _name _libdir) # ARGN: library names, then _include_hint
        # 解析可变参数：前 N-1 个是库名，最后一个是 include_hint
        set(_names "${ARGN}")
        list(POP_BACK _names _include_hint)
        if(EXISTS "${DCP_THIRD_PARTY_LIBDIR}/${_libdir}")
            if(NOT "${_include_hint}" STREQUAL "" AND EXISTS "${DCP_THIRD_PARTY_ROOT}/include/${_include_hint}")
                set(${_name}_INCLUDE_DIR "${DCP_THIRD_PARTY_ROOT}/include" CACHE PATH "${_name} include (third_party)" FORCE)
            endif()
            find_library(${_name}_LIBRARY NAMES ${_names} PATHS "${DCP_THIRD_PARTY_LIBDIR}/${_libdir}" NO_DEFAULT_PATH REQUIRED)
            set(${_name}_LIBRARIES "${${_name}_LIBRARY}" CACHE STRING "${_name} libraries (third_party)" FORCE)
            message(STATUS "${_name} found: ${${_name}_LIBRARY}")
        endif()
    endmacro()

    dcp_find_third_party(OpenSSL_SSL  openssl ssl libssl.so openssl)
    dcp_find_third_party(OpenSSL_Crypto openssl crypto libcrypto.so "")
    set(OPENSSL_LIBRARIES "${OPENSSL_SSL_LIBRARY}" "${OPENSSL_CRYPTO_LIBRARY}" CACHE STRING "OpenSSL libraries (third_party)" FORCE)

    dcp_find_third_party(Protobuf protobuf protobuf libprotobuf.so "google/protobuf")
    dcp_find_third_party(GFLAGS gflag gflags libgflags.so gflag)
    dcp_find_third_party(ZLIB zlib z libz.so zlib)
    dcp_find_third_party(LEVELDB leveldb leveldb libleveldb.so leveldb)

    # brpc: 特殊 include 路径
    if(EXISTS "${DCP_THIRD_PARTY_LIBDIR}/brpc")
        if(EXISTS "${DCP_THIRD_PARTY_ROOT}/include/brpc/brpc/server.h")
            set(BRPC_INCLUDE_DIR "${DCP_THIRD_PARTY_ROOT}/include/brpc" CACHE PATH "brpc headers (third_party)" FORCE)
        endif()
        find_library(BRPC_LIBRARY NAMES brpc libbrpc.so PATHS "${DCP_THIRD_PARTY_LIBDIR}/brpc" NO_DEFAULT_PATH REQUIRED)
        set(BRPC_LIBRARIES "${BRPC_LIBRARY}" CACHE STRING "brpc libraries (third_party)" FORCE)
        message(STATUS "brpc found: ${BRPC_LIBRARY}")
    endif()

    dcp_find_third_party(YAML_CPP yaml-cpp yaml-cpp libyaml-cpp.so yaml-cpp)
endif()

# ========== protoc 托管 ==========
set(DCP_PROTOC_EXECUTABLE "${CMAKE_SOURCE_DIR}/third_party/tools/${DCP_TARGET_ARCH}/protoc")
if(NOT EXISTS "${DCP_PROTOC_EXECUTABLE}")
    message(FATAL_ERROR "protoc not found at ${DCP_PROTOC_EXECUTABLE}; copy protoc to third_party/tools/${DCP_TARGET_ARCH}/")
endif()

# 托管的 protoc 动态依赖同架构 protobuf 目录中的 libprotoc 与 libprotobuf。
# 通过统一命令注入加载路径，确保配置探测和构建期代码生成使用相同运行环境。
set(DCP_PROTOC_RUNTIME_LIBRARY_DIR "${DCP_THIRD_PARTY_LIBDIR}/protobuf")
set(DCP_PROTOC_LIBRARY_PATH "${DCP_PROTOC_RUNTIME_LIBRARY_DIR}")
if(DEFINED ENV{LD_LIBRARY_PATH} AND NOT "$ENV{LD_LIBRARY_PATH}" STREQUAL "")
    string(APPEND DCP_PROTOC_LIBRARY_PATH ":$ENV{LD_LIBRARY_PATH}")
endif()
set(DCP_PROTOC_COMMAND
    "${CMAKE_COMMAND}" -E env
    "LD_LIBRARY_PATH=${DCP_PROTOC_LIBRARY_PATH}"
    "${DCP_PROTOC_EXECUTABLE}"
)

# protoc 版本兼容性：Ubuntu 22.04 protoc 3.12 需要 --experimental_allow_proto3_optional
set(DCP_PROTOC_EXTRA_ARGS "")
execute_process(
    COMMAND ${DCP_PROTOC_COMMAND} --version
    OUTPUT_VARIABLE _PROTOC_VERSION_OUTPUT
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_VARIABLE _PROTOC_VERSION_ERROR
    ERROR_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE _PROTOC_VERSION_RESULT
)
if(NOT _PROTOC_VERSION_RESULT EQUAL 0)
    message(FATAL_ERROR "protoc 执行失败：${_PROTOC_VERSION_ERROR}")
endif()
if(_PROTOC_VERSION_OUTPUT MATCHES "libprotoc ([0-9]+\\.[0-9]+)")
    set(_PROTOC_VERSION "${CMAKE_MATCH_1}")
    if(_PROTOC_VERSION VERSION_LESS "3.15.0")
        list(APPEND DCP_PROTOC_EXTRA_ARGS "--experimental_allow_proto3_optional")
    endif()
endif()

# ========== 创建导入目标 ==========
# Protobuf
if(NOT TARGET protobuf::libprotobuf)
    add_library(protobuf::libprotobuf SHARED IMPORTED GLOBAL)
    set_target_properties(protobuf::libprotobuf PROPERTIES
        IMPORTED_LOCATION "${Protobuf_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${Protobuf_INCLUDE_DIR}"
    )
endif()

# gflags
if(NOT TARGET gflags)
    add_library(gflags SHARED IMPORTED GLOBAL)
    set_target_properties(gflags PROPERTIES
        IMPORTED_LOCATION "${GFLAGS_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${GFLAGS_INCLUDE_DIR}"
    )
endif()

# OpenSSL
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

# yaml-cpp
find_path(DCP_YAML_CPP_INCLUDE_DIR NAMES yaml-cpp/yaml.h REQUIRED)
if(NOT TARGET yaml-cpp)
    add_library(yaml-cpp SHARED IMPORTED GLOBAL)
    set_target_properties(yaml-cpp PROPERTIES
        IMPORTED_LOCATION "${YAML_CPP_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${YAML_CPP_INCLUDE_DIR}"
    )
endif()

# brpc
if(NOT TARGET brpc::brpc)
    add_library(brpc::brpc SHARED IMPORTED GLOBAL)
    set_target_properties(brpc::brpc PROPERTIES
        IMPORTED_LOCATION "${BRPC_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${BRPC_INCLUDE_DIR}"
    )
endif()

# ========== dcp:: 别名目标 ==========
add_library(dcp::gflags ALIAS gflags)
add_library(dcp::brpc ALIAS brpc::brpc)
add_library(dcp::yaml_cpp ALIAS yaml-cpp)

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
