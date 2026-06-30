# dcp_generic_plugin — 通用插件 wrapper .so（编译一次，所有运行时加载的插件共用）
#
# 通过 model_info.json 零代码适配预编译 .so。包含 DylibLoader.cpp 使其自举：
# GenericDylibPlugin::Initialize() 内调用 SafeDlopen，无需宿主进程导出符号。
# generic_log.h 为本 .so 私有头，不对外暴露。

add_library(dcp_generic_plugin SHARED
    GenericDylibPlugin.cpp
    DylibLoader.cpp
)

target_include_directories(dcp_generic_plugin PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${PROJECT_SOURCE_DIR}/src/common
)

target_link_libraries(dcp_generic_plugin PRIVATE
    dcp::plugin_sdk
    dcp_external_includes
    pthread
    ${CMAKE_DL_LIBS}
)

target_compile_options(dcp_generic_plugin PRIVATE -Wno-error)

set_target_properties(dcp_generic_plugin PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/lib"
)
