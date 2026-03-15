# Bellhop algorithms integration for DCP
#
# Two modes:
#   1. Source build (default, DCP_BELLHOP_USE_PREBUILT=OFF): compile from vendored sources
#   2. Prebuilt (DCP_BELLHOP_USE_PREBUILT=ON): use pre-compiled library from third_party/bellhop

option(DCP_BELLHOP_USE_PREBUILT "Use pre-compiled bellhop library from third_party" OFF)

if(DCP_BELLHOP_USE_PREBUILT)
    # Imported target mode: link against pre-compiled libbellhop_core.so
    set(BELLHOP_THIRD_PARTY "${PROJECT_SOURCE_DIR}/third_party/bellhop")

    add_library(bellhop_core SHARED IMPORTED GLOBAL)
    set_target_properties(bellhop_core PROPERTIES
        IMPORTED_LOCATION "${BELLHOP_THIRD_PARTY}/lib/${DCP_TARGET_ARCH}/libbellhop_core.so"
        INTERFACE_INCLUDE_DIRECTORIES "${BELLHOP_THIRD_PARTY}/include"
    )

    if(NOT EXISTS "${BELLHOP_THIRD_PARTY}/lib/${DCP_TARGET_ARCH}/libbellhop_core.so")
        message(WARNING "Pre-built bellhop_core not found at "
            "${BELLHOP_THIRD_PARTY}/lib/${DCP_TARGET_ARCH}/libbellhop_core.so. "
            "Set DCP_BELLHOP_USE_PREBUILT=OFF to build from source.")
    endif()
else()
    # Source build mode: compile from vendored bellhop-ly-main sources
    file(GLOB BELLHOPLY_SRC
        "${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/src/algorithm/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/src/module/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/src/util/*.cpp"
    )

    add_library(bellhop_core SHARED ${BELLHOPLY_SRC})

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

    # Also install headers to third_party/bellhop/include for future prebuilt use
    # (This is a convenience; the actual migration is a manual step)
endif()
