# Bellhop algorithms integration for DCP

# This CMakeLists.txt builds the bellhop_core shared library from the
# vendored bellhop-ly-main sources so that dcp worker can link to it.

file(GLOB BELLHOPLY_SRC
    "${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/src/algorithm/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/src/module/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/src/util/*.cpp"
)

add_library(bellhop_core SHARED ${BELLHOPLY_SRC})

# Public include directories so that consumers can simply `#include "bhc_interface.h"`.
# We also expose internal directories that some headers rely on.

target_include_directories(bellhop_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/include
        ${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/src/algorithm
        ${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/src/module
        ${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/src/util
        ${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/eigen
        ${DCP_THIRD_PARTY_INCLUDE}
)

target_compile_options(bellhop_core PRIVATE -Wno-error)
