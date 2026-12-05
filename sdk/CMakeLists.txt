# C ABI 是安装 SDK；框架和仓内测试使用未安装的内部 C++ 目标。
include(GNUInstallDirs)

add_library(dcp_plugin_abi INTERFACE)
add_library(dcp::plugin_abi ALIAS dcp_plugin_abi)
target_include_directories(dcp_plugin_abi INTERFACE "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
target_include_directories(dcp_plugin_abi INTERFACE "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
set_target_properties(dcp_plugin_abi PROPERTIES EXPORT_NAME plugin_abi)
install(TARGETS dcp_plugin_abi EXPORT DcpPluginAbiTargets COMPONENT plugin_abi)
install(EXPORT DcpPluginAbiTargets NAMESPACE dcp:: FILE DcpPluginAbiConfig.cmake
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/DcpPluginAbi" COMPONENT plugin_abi)
install(FILES include/dcp/plugin/Abi.h DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/dcp/plugin" COMPONENT plugin_abi)
