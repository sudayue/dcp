# 本地构建时优先使用仓库内 third_party/include 与 third_party/libs/<arch>。
# 在根 CMakeLists.txt 中于 include(DcpDependencies) 之前 include 本文件（需已定义 DCP_TARGET_ARCH）。
# 注意：当使用 vcpkg 工具链时，此文件自动跳过，由 vcpkg 管理依赖。

cmake_minimum_required(VERSION 3.16)

# 检测是否使用 vcpkg 工具链
if(DEFINED CMAKE_TOOLCHAIN_FILE AND CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg")
    message(STATUS "Using vcpkg toolchain, skipping third_party configuration")
    set(DCP_USE_THIRD_PARTY OFF)
    return()
endif()

set(DCP_THIRD_PARTY_ROOT "${CMAKE_SOURCE_DIR}/third_party")
set(DCP_THIRD_PARTY_LIBDIR "${DCP_THIRD_PARTY_ROOT}/libs/${DCP_TARGET_ARCH}")

option(DCP_USE_THIRD_PARTY "Prefer headers/libs under third_party for local builds" ON)

if(NOT EXISTS "${DCP_THIRD_PARTY_LIBDIR}")
    set(DCP_USE_THIRD_PARTY OFF CACHE BOOL
        "Prefer third_party tree (auto-off: third_party/libs/${DCP_TARGET_ARCH} missing)" FORCE)
    message(STATUS "DCP_USE_THIRD_PARTY=OFF (no ${DCP_THIRD_PARTY_LIBDIR})")
endif()

if(DCP_USE_THIRD_PARTY)
    message(STATUS "DCP_USE_THIRD_PARTY=ON root=${DCP_THIRD_PARTY_ROOT} libdir=${DCP_THIRD_PARTY_LIBDIR}")

    list(PREPEND CMAKE_PREFIX_PATH "${DCP_THIRD_PARTY_ROOT}")

    set(_dcp_tp_subdirs gflag openssl protobuf zlib leveldb brpc)
    foreach(_s IN LISTS _dcp_tp_subdirs)
        set(_p "${DCP_THIRD_PARTY_LIBDIR}/${_s}")
        if(EXISTS "${_p}")
            list(PREPEND CMAKE_PREFIX_PATH "${_p}")
            list(APPEND CMAKE_BUILD_RPATH "${_p}")
        endif()
    endforeach()

    set(_pkgc "$ENV{PKG_CONFIG_PATH}")
    foreach(_pkg IN ITEMS openssl gflag)
        set(_pcd "${DCP_THIRD_PARTY_LIBDIR}/${_pkg}/pkgconfig")
        if(EXISTS "${_pcd}")
            if(_pkgc)
                set(ENV{PKG_CONFIG_PATH} "${_pcd}:${_pkgc}")
            else()
                set(ENV{PKG_CONFIG_PATH} "${_pcd}")
            endif()
            set(_pkgc "$ENV{PKG_CONFIG_PATH}")
        endif()
    endforeach()

    if(EXISTS "${DCP_THIRD_PARTY_LIBDIR}/openssl")
        set(OPENSSL_ROOT_DIR "${DCP_THIRD_PARTY_LIBDIR}/openssl" CACHE PATH "OpenSSL root (third_party)" FORCE)
        if(EXISTS "${DCP_THIRD_PARTY_ROOT}/include/openssl")
            set(OPENSSL_INCLUDE_DIR "${DCP_THIRD_PARTY_ROOT}/include" CACHE PATH "OpenSSL include (third_party)" FORCE)
        endif()
        find_library(OPENSSL_SSL_LIBRARY NAMES ssl PATHS "${DCP_THIRD_PARTY_LIBDIR}/openssl" NO_DEFAULT_PATH)
        find_library(OPENSSL_CRYPTO_LIBRARY NAMES crypto PATHS "${DCP_THIRD_PARTY_LIBDIR}/openssl" NO_DEFAULT_PATH)
    endif()

    if(EXISTS "${DCP_THIRD_PARTY_ROOT}/bin/protoc")
        set(Protobuf_PROTOC_EXECUTABLE "${DCP_THIRD_PARTY_ROOT}/bin/protoc" CACHE FILEPATH "protoc (third_party)" FORCE)
    endif()

    if(EXISTS "${DCP_THIRD_PARTY_ROOT}/include/brpc/brpc/server.h")
        set(BRPC_INCLUDE_DIR "${DCP_THIRD_PARTY_ROOT}/include/brpc" CACHE PATH "brpc headers (third_party)" FORCE)
    endif()

    find_library(DCP_THIRD_PARTY_BRPC_LIB NAMES brpc PATHS "${DCP_THIRD_PARTY_LIBDIR}/brpc" NO_DEFAULT_PATH)
    if(DCP_THIRD_PARTY_BRPC_LIB)
        set(BRPC_LIBRARY "${DCP_THIRD_PARTY_BRPC_LIB}" CACHE FILEPATH "libbrpc (third_party)" FORCE)
    elseif(EXISTS "${DCP_THIRD_PARTY_ROOT}/include/brpc/brpc/server.h")
        # 仅有头文件、未放置 libbrpc.so 时，允许从常见前缀（如本机 make install 到 /usr/local）解析动态库
        list(APPEND CMAKE_PREFIX_PATH /usr/local)
        message(STATUS "third_party: brpc headers present but no libs/${DCP_TARGET_ARCH}/brpc/libbrpc.so; will also search /usr/local (install brpc or add the .so under third_party/libs/...)")
    endif()
endif()
