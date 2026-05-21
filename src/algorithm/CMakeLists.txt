# Bellhop algorithms integration for DCP
#
# Two modes:
#   1. Source build (default, DCP_BELLHOP_USE_PREBUILT=OFF): compile from vendored sources
#   2. Prebuilt (DCP_BELLHOP_USE_PREBUILT=ON): use pre-compiled library under plugins/bellhop/prebuilt/

option(DCP_BELLHOP_USE_PREBUILT "Use pre-compiled bellhop library from plugins/bellhop/prebuilt" OFF)

if(DCP_BELLHOP_USE_PREBUILT)
    # Imported target mode: link against pre-compiled libbellhop_core.so
    set(BELLHOP_PREBUILT_ROOT "${PROJECT_SOURCE_DIR}/plugins/bellhop/prebuilt")

    add_library(bellhop_core SHARED IMPORTED GLOBAL)
    set_target_properties(bellhop_core PROPERTIES
        IMPORTED_LOCATION "${BELLHOP_PREBUILT_ROOT}/lib/${DCP_TARGET_ARCH}/libbellhop_core.so"
        INTERFACE_INCLUDE_DIRECTORIES "${BELLHOP_PREBUILT_ROOT}/include"
    )

    if(NOT EXISTS "${BELLHOP_PREBUILT_ROOT}/lib/${DCP_TARGET_ARCH}/libbellhop_core.so")
        message(WARNING "Pre-built bellhop_core not found at "
            "${BELLHOP_PREBUILT_ROOT}/lib/${DCP_TARGET_ARCH}/libbellhop_core.so. "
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
            ${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main
            ${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/include
            ${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/src/algorithm
            ${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/src/module
            ${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/src/util
            ${CMAKE_CURRENT_SOURCE_DIR}/bellhop-ly-main/eigen
    )

    target_compile_options(bellhop_core PRIVATE -Wno-error)

    target_link_libraries(bellhop_core PUBLIC dcp_external_includes)
endif()

# ==================== 算法静态注册聚合 ====================
#
# 将所有算法的静态注册源文件聚合到一个库中，供 Standalone 模式链接。
# 新增算法时，只需在此列表添加对应的注册源文件，无需修改 Standalone 的 CMakeLists.txt。

set(DCP_ALGORITHM_REGISTRATION_SOURCES
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/src/BellhopAlgorithm.cpp
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/src/BellhopCompute.cpp
    # 新增算法注册源文件在此添加，例如：
    # ${PROJECT_SOURCE_DIR}/plugins/newalgo/src/NewAlgoAlgorithm.cpp
)

add_library(dcp_algorithm_registrations STATIC ${DCP_ALGORITHM_REGISTRATION_SOURCES})

target_include_directories(dcp_algorithm_registrations
    PUBLIC
        ${PROJECT_SOURCE_DIR}/src/common
        ${CMAKE_BINARY_DIR}/src/common  # protobuf 生成文件
)

target_link_libraries(dcp_algorithm_registrations
    PUBLIC
        bellhop_core
        dcp_common
)

target_compile_options(dcp_algorithm_registrations PRIVATE -Wno-error)
