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

    # OpenSSL
    if(EXISTS "${DCP_THIRD_PARTY_LIBDIR}/openssl")
        set(OPENSSL_ROOT_DIR "${DCP_THIRD_PARTY_LIBDIR}/openssl" CACHE PATH "OpenSSL root (third_party)" FORCE)
        if(EXISTS "${DCP_THIRD_PARTY_ROOT}/include/openssl")
            set(OPENSSL_INCLUDE_DIR "${DCP_THIRD_PARTY_ROOT}/include" CACHE PATH "OpenSSL include (third_party)" FORCE)
        endif()
        find_library(OPENSSL_SSL_LIBRARY NAMES ssl libssl.so PATHS "${DCP_THIRD_PARTY_LIBDIR}/openssl" NO_DEFAULT_PATH REQUIRED)
        find_library(OPENSSL_CRYPTO_LIBRARY NAMES crypto libcrypto.so PATHS "${DCP_THIRD_PARTY_LIBDIR}/openssl" NO_DEFAULT_PATH REQUIRED)
        set(OPENSSL_LIBRARIES "${OPENSSL_SSL_LIBRARY}" "${OPENSSL_CRYPTO_LIBRARY}" CACHE STRING "OpenSSL libraries (third_party)" FORCE)
        message(STATUS "OpenSSL found: ${OPENSSL_SSL_LIBRARY}")
    endif()

    # Protobuf
    if(EXISTS "${DCP_THIRD_PARTY_LIBDIR}/protobuf")
        if(EXISTS "${DCP_THIRD_PARTY_ROOT}/include/google/protobuf")
            set(Protobuf_INCLUDE_DIR "${DCP_THIRD_PARTY_ROOT}/include" CACHE PATH "Protobuf include (third_party)" FORCE)
        endif()
        find_library(Protobuf_LIBRARY NAMES protobuf libprotobuf.so PATHS "${DCP_THIRD_PARTY_LIBDIR}/protobuf" NO_DEFAULT_PATH REQUIRED)
        set(Protobuf_LIBRARIES "${Protobuf_LIBRARY}" CACHE STRING "Protobuf libraries (third_party)" FORCE)
        message(STATUS "Protobuf found: ${Protobuf_LIBRARY}")
    endif()

    # gflags
    if(EXISTS "${DCP_THIRD_PARTY_LIBDIR}/gflag")
        if(EXISTS "${DCP_THIRD_PARTY_ROOT}/include/gflag")
            set(GFLAGS_INCLUDE_DIR "${DCP_THIRD_PARTY_ROOT}/include" CACHE PATH "gflags include (third_party)" FORCE)
        endif()
        find_library(GFLAGS_LIBRARY NAMES gflags libgflags.so PATHS "${DCP_THIRD_PARTY_LIBDIR}/gflag" NO_DEFAULT_PATH REQUIRED)
        set(GFLAGS_LIBRARIES "${GFLAGS_LIBRARY}" CACHE STRING "gflags libraries (third_party)" FORCE)
        message(STATUS "gflags found: ${GFLAGS_LIBRARY}")
    endif()

    # zlib
    if(EXISTS "${DCP_THIRD_PARTY_LIBDIR}/zlib")
        if(EXISTS "${DCP_THIRD_PARTY_ROOT}/include/zlib")
            set(ZLIB_INCLUDE_DIR "${DCP_THIRD_PARTY_ROOT}/include" CACHE PATH "zlib include (third_party)" FORCE)
        endif()
        find_library(ZLIB_LIBRARY NAMES z libz.so PATHS "${DCP_THIRD_PARTY_LIBDIR}/zlib" NO_DEFAULT_PATH REQUIRED)
        set(ZLIB_LIBRARIES "${ZLIB_LIBRARY}" CACHE STRING "zlib libraries (third_party)" FORCE)
        message(STATUS "zlib found: ${ZLIB_LIBRARY}")
    endif()

    # LevelDB
    if(EXISTS "${DCP_THIRD_PARTY_LIBDIR}/leveldb")
        if(EXISTS "${DCP_THIRD_PARTY_ROOT}/include/leveldb")
            set(LEVELDB_INCLUDE_DIR "${DCP_THIRD_PARTY_ROOT}/include" CACHE PATH "LevelDB include (third_party)" FORCE)
        endif()
        find_library(LEVELDB_LIBRARY NAMES leveldb libleveldb.so PATHS "${DCP_THIRD_PARTY_LIBDIR}/leveldb" NO_DEFAULT_PATH REQUIRED)
        set(LEVELDB_LIBRARIES "${LEVELDB_LIBRARY}" CACHE STRING "LevelDB libraries (third_party)" FORCE)
        message(STATUS "LevelDB found: ${LEVELDB_LIBRARY}")
    endif()

    # brpc
    if(EXISTS "${DCP_THIRD_PARTY_LIBDIR}/brpc")
        if(EXISTS "${DCP_THIRD_PARTY_ROOT}/include/brpc/brpc/server.h")
            set(BRPC_INCLUDE_DIR "${DCP_THIRD_PARTY_ROOT}/include/brpc" CACHE PATH "brpc headers (third_party)" FORCE)
        endif()
        find_library(BRPC_LIBRARY NAMES brpc libbrpc.so PATHS "${DCP_THIRD_PARTY_LIBDIR}/brpc" NO_DEFAULT_PATH REQUIRED)
        set(BRPC_LIBRARIES "${BRPC_LIBRARY}" CACHE STRING "brpc libraries (third_party)" FORCE)
        message(STATUS "brpc found: ${BRPC_LIBRARY}")
    endif()

    # yaml-cpp
    if(EXISTS "${DCP_THIRD_PARTY_LIBDIR}/yaml-cpp")
        if(EXISTS "${DCP_THIRD_PARTY_ROOT}/include/yaml-cpp")
            set(YAML_CPP_INCLUDE_DIR "${DCP_THIRD_PARTY_ROOT}/include" CACHE PATH "yaml-cpp include (third_party)" FORCE)
        endif()
        find_library(YAML_CPP_LIBRARY NAMES yaml-cpp libyaml-cpp.so PATHS "${DCP_THIRD_PARTY_LIBDIR}/yaml-cpp" NO_DEFAULT_PATH REQUIRED)
        set(YAML_CPP_LIBRARIES "${YAML_CPP_LIBRARY}" CACHE STRING "yaml-cpp libraries (third_party)" FORCE)
        message(STATUS "yaml-cpp found: ${YAML_CPP_LIBRARY}")
    endif()
endif()

# ========== protoc 托管 ==========
set(DCP_PROTOC_EXECUTABLE "${CMAKE_SOURCE_DIR}/third_party/tools/${DCP_TARGET_ARCH}/protoc")
if(NOT EXISTS "${DCP_PROTOC_EXECUTABLE}")
    message(FATAL_ERROR "protoc not found at ${DCP_PROTOC_EXECUTABLE}; copy protoc to third_party/tools/${DCP_TARGET_ARCH}/")
endif()

# protoc 版本兼容性：Ubuntu 22.04 protoc 3.12 需要 --experimental_allow_proto3_optional
set(DCP_PROTOC_EXTRA_ARGS "")
execute_process(
    COMMAND "${DCP_PROTOC_EXECUTABLE}" --version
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
