# Bellhop 插件：bellhop_core 算法库 + IPlugin 接口实现
#
# 两层隔离：
#   - bellhop_core：纯算法计算库（bellhop-ly-main/），不依赖 dcp_common
#   - dcp_bellhop_plugin：IPlugin 接口实现（src/），通过头文件调用 bellhop_core
#
# 两种构建模式：
#   1. 源码编译（默认，DCP_BELLHOP_USE_PREBUILT=OFF）
#   2. 预编译库（DCP_BELLHOP_USE_PREBUILT=ON，从 prebuilt/ 加载）

option(DCP_BELLHOP_USE_PREBUILT "Use pre-compiled bellhop library from plugins/bellhop/prebuilt" OFF)

# ==================== bellhop_core 算法库 ====================

if(DCP_BELLHOP_USE_PREBUILT)
    set(BELLHOP_PREBUILT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/prebuilt")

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

# ==================== dcp_bellhop_plugin 插件接口 ====================

add_library(dcp_bellhop_plugin SHARED
    src/BellhopPlugin.cpp
)

target_include_directories(dcp_bellhop_plugin
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${PROJECT_SOURCE_DIR}/src/common
        ${PROJECT_SOURCE_DIR}/src/common/plugin
)

target_link_libraries(dcp_bellhop_plugin PRIVATE dcp_common bellhop_core dl)

set_target_properties(dcp_bellhop_plugin PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/plugins/bellhop/lib"
)

target_compile_options(dcp_bellhop_plugin PRIVATE -Wno-error)

# 将 plugin.yaml 复制到构建树
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/plugin.yaml
    ${PROJECT_BINARY_DIR}/plugins/bellhop/plugin.yaml
    COPYONLY
)
