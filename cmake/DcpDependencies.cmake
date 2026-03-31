# Resolves external dependencies via find_package（容器内 /usr/local，或 DCP_USE_THIRD_PARTY 时仓库 third_party）。
# Sets DCP_PROTOC_EXECUTABLE and interface target dcp_external_includes (SYSTEM headers for dependents).

cmake_minimum_required(VERSION 3.16)

set(CMAKE_FIND_USE_CMAKE_SYSTEM_PATH TRUE)

find_package(Protobuf REQUIRED)
# Ubuntu 22.04 ships protoc 3.12; proto3 `optional` needs this until protobuf >= 3.15.
set(DCP_PROTOC_EXTRA_ARGS "")
if(Protobuf_VERSION VERSION_LESS "3.15.0")
    list(APPEND DCP_PROTOC_EXTRA_ARGS "--experimental_allow_proto3_optional")
endif()
find_package(gflags REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(ZLIB REQUIRED)
find_package(yaml-cpp REQUIRED)
find_package(brpc REQUIRED)
find_library(DCP_UUID_LIBRARY NAMES uuid REQUIRED)
find_path(DCP_UUID_INCLUDE_DIR NAMES uuid/uuid.h REQUIRED)
find_path(DCP_YAML_CPP_INCLUDE_DIR NAMES yaml-cpp/yaml.h REQUIRED)

set(DCP_PROTOC_EXECUTABLE "${Protobuf_PROTOC_EXECUTABLE}")
if(NOT DCP_PROTOC_EXECUTABLE)
    message(FATAL_ERROR "Protobuf_PROTOC_EXECUTABLE not set; install protobuf-compiler")
endif()

# Normalize brpc target from Findbrpc.cmake or upstream config into dcp::brpc.
if(TARGET brpc::brpc)
    add_library(dcp::brpc ALIAS brpc::brpc)
    get_target_property(_dcp_brpc_inc brpc::brpc INTERFACE_INCLUDE_DIRECTORIES)
elseif(TARGET brpc)
    add_library(dcp::brpc ALIAS brpc)
    get_target_property(_dcp_brpc_inc brpc INTERFACE_INCLUDE_DIRECTORIES)
elseif(DEFINED BRPC_LIBRARIES)
    find_path(DCP_BRPC_INCLUDE_DIR NAMES brpc/server.h REQUIRED)
    add_library(dcp::brpc UNKNOWN IMPORTED GLOBAL)
    set_target_properties(dcp::brpc PROPERTIES
        IMPORTED_LOCATION "${BRPC_LIBRARIES}"
        INTERFACE_INCLUDE_DIRECTORIES "${DCP_BRPC_INCLUDE_DIR}"
    )
    set(_dcp_brpc_inc "${DCP_BRPC_INCLUDE_DIR}")
else()
    message(FATAL_ERROR "find_package(brpc) succeeded but no usable target found (expected brpc::brpc or brpc)")
endif()

add_library(dcp::uuid SHARED IMPORTED GLOBAL)
set_target_properties(dcp::uuid PROPERTIES
    IMPORTED_LOCATION "${DCP_UUID_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${DCP_UUID_INCLUDE_DIR}"
)

add_library(dcp_external_includes INTERFACE)
target_include_directories(dcp_external_includes SYSTEM INTERFACE
    ${Protobuf_INCLUDE_DIRS}
    ${_dcp_brpc_inc}
    ${DCP_YAML_CPP_INCLUDE_DIR}
)

set(CMAKE_SKIP_BUILD_RPATH FALSE)
if(CMAKE_PREFIX_PATH)
    list(GET CMAKE_PREFIX_PATH 0 _dcp_first_prefix)
    set(_dcp_extra_rpath "${_dcp_first_prefix}/lib")
    if(EXISTS "${_dcp_extra_rpath}")
        list(APPEND CMAKE_BUILD_RPATH "${_dcp_extra_rpath}")
    endif()
endif()

if(TARGET gflags::gflags)
    add_library(dcp::gflags ALIAS gflags::gflags)
elseif(TARGET gflags)
    add_library(dcp::gflags ALIAS gflags)
else()
    message(FATAL_ERROR "gflags target not found (expected gflags::gflags or gflags)")
endif()

if(TARGET yaml-cpp::yaml-cpp)
    add_library(dcp::yaml_cpp ALIAS yaml-cpp::yaml-cpp)
elseif(TARGET yaml-cpp)
    add_library(dcp::yaml_cpp ALIAS yaml-cpp)
else()
    message(FATAL_ERROR "yaml-cpp target not found (expected yaml-cpp::yaml-cpp or yaml-cpp)")
endif()

set(CMAKE_INSTALL_RPATH "$ORIGIN/../lib:$ORIGIN/lib")
set(CMAKE_BUILD_WITH_INSTALL_RPATH FALSE)
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH TRUE)

message(STATUS "DCP_PROTOC_EXECUTABLE=${DCP_PROTOC_EXECUTABLE}")
