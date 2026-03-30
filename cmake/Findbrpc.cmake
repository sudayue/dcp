# Find brpc library and headers.
# Provides:
#   brpc_FOUND
#   BRPC_INCLUDE_DIR
#   BRPC_LIBRARY
#   brpc::brpc (imported target)

find_path(BRPC_INCLUDE_DIR
    NAMES brpc/server.h
    PATH_SUFFIXES include
    HINTS
        ${CMAKE_PREFIX_PATH}
        $ENV{BRPC_ROOT}
)

find_library(BRPC_LIBRARY
    NAMES brpc
    PATH_SUFFIXES lib lib64
    HINTS
        ${CMAKE_PREFIX_PATH}
        $ENV{BRPC_ROOT}
)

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
