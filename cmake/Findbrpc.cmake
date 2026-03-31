# Find brpc library and headers.
# Provides:
#   brpc_FOUND
#   BRPC_INCLUDE_DIR
#   BRPC_LIBRARY
#   brpc::brpc (imported target)
#
# 若已通过 -DBRPC_INCLUDE_DIR / DcpThirdParty.cmake 设置且存在 brpc/server.h，则不再搜索。

if(NOT BRPC_INCLUDE_DIR OR NOT EXISTS "${BRPC_INCLUDE_DIR}/brpc/server.h")
    find_path(BRPC_INCLUDE_DIR
        NAMES brpc/server.h
        PATH_SUFFIXES include
        HINTS
            ${CMAKE_PREFIX_PATH}
            $ENV{BRPC_ROOT}
            "${CMAKE_SOURCE_DIR}/third_party/include/brpc"
    )
endif()

if(NOT BRPC_LIBRARY)
    set(_dcp_find_brpc_lib_hints "${CMAKE_PREFIX_PATH}" "$ENV{BRPC_ROOT}")
    if(DEFINED ENV{CMAKE_PREFIX_PATH})
        string(REPLACE ":" ";" _dcp_env_prefix "$ENV{CMAKE_PREFIX_PATH}")
        list(APPEND _dcp_find_brpc_lib_hints ${_dcp_env_prefix})
    endif()
    if(DEFINED DCP_TARGET_ARCH)
        list(APPEND _dcp_find_brpc_lib_hints "${CMAKE_SOURCE_DIR}/third_party/libs/${DCP_TARGET_ARCH}/brpc")
    endif()
    find_library(BRPC_LIBRARY
        NAMES brpc
        PATH_SUFFIXES lib lib64
        HINTS ${_dcp_find_brpc_lib_hints}
        PATHS
            /usr/local
            /opt/local
            /usr
    )
endif()

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(brpc
    REQUIRED_VARS BRPC_INCLUDE_DIR BRPC_LIBRARY
)

if(brpc_FOUND AND NOT TARGET brpc::brpc)
    add_library(brpc::brpc UNKNOWN IMPORTED)
    set_target_properties(brpc::brpc PROPERTIES
        IMPORTED_LOCATION "${BRPC_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${BRPC_INCLUDE_DIR}"
    )
endif()
