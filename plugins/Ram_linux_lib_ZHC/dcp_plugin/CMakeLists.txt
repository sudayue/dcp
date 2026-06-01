# ZHC 插件：mock 源在 dcp_plugin/mock/（非标准位置），其余由通用函数自动配置。
include(${PROJECT_SOURCE_DIR}/plugins/common/dcp_plugin_helpers.cmake)

option(DCP_ZHC_USE_MOCK "Use mock x86_64 ZHC library" OFF)

if(DCP_ZHC_USE_MOCK)
    dcp_configure_plugin(MOCK)
    message(STATUS "ZHC plugin: using MOCK library (x86_64)")
else()
    dcp_configure_plugin()
    message(STATUS "ZHC plugin: using REAL library (ARM64)")
endif()
