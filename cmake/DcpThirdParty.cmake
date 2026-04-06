# 本地构建时仅使用仓库内 third_party/include 与 third_party/libs/<arch>。
# 在根 CMakeLists.txt 中于 include(DcpDependencies) 之前 include 本文件（需已定义 DCP_TARGET_ARCH）。

cmake_minimum_required(VERSION 3.16)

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

    # 添加 third_party 根目录和各子目录到 CMAKE_PREFIX_PATH
    list(PREPEND CMAKE_PREFIX_PATH "${DCP_THIRD_PARTY_ROOT}")

    set(_dcp_tp_subdirs gflag openssl protobuf zlib leveldb brpc yaml-cpp)
    foreach(_s IN LISTS _dcp_tp_subdirs)
        set(_p "${DCP_THIRD_PARTY_LIBDIR}/${_s}")
        if(EXISTS "${_p}")
            list(PREPEND CMAKE_PREFIX_PATH "${_p}")
            list(APPEND CMAKE_BUILD_RPATH "${_p}")
        endif()
    endforeach()

    # ========== 各依赖配置 ==========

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
        if(EXISTS "${DCP_THIRD_PARTY_ROOT}/include/openssl")
            set(OPENSSL_INCLUDE_DIR "${DCP_THIRD_PARTY_ROOT}/include" CACHE PATH "OpenSSL include (third_party)" FORCE)
        endif()
        find_library(OPENSSL_SSL_LIBRARY NAMES ssl PATHS "${DCP_THIRD_PARTY_LIBDIR}/openssl" NO_DEFAULT_PATH)
        find_library(OPENSSL_CRYPTO_LIBRARY NAMES crypto PATHS "${DCP_THIRD_PARTY_LIBDIR}/openssl" NO_DEFAULT_PATH)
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
