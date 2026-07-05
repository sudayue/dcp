# dcp_model_manager — ZIP 格式插件（通用 IPlugin wrapper）
#
# model_manager 是 ZIP 格式插件的专属实现：dlopen 预编译算法 .so，经 IPlugin 接口适配。
# 由框架宿主 dcp_plugin_host 在 ZIP 插件包（仅 model_info.json + 算法 .so）场景下加载。
#
# 路线 A：GenericDylibPlugin::Initialize 接管 ZIP 注册数据计算（读 model_info.json、
# 算 SHA256 plugin_id、匹配 catalog），写入 manifest；框架宿主通过 GetManifest() 取字段注册。
#
# 零 brpc、零 dcp_common：日志走 loader_log.h，避免与宿主重复静态注册 proto/gflags。

# ===== libdcp_model_manager.so（ZIP 插件 wrapper） =====

add_library(dcp_model_manager SHARED
    loader/GenericDylibPlugin.cpp
    loader/DylibLoader.cpp
    model_info.cpp
    model_id.cpp
    catalog.cpp
)

target_include_directories(dcp_model_manager
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/loader
)

target_link_libraries(dcp_model_manager
    PRIVATE
        dcp::plugin_sdk
        dcp::yaml_cpp
        nlohmann_json::nlohmann_json
        OpenSSL::Crypto
        pthread
        dl
)

set_target_properties(dcp_model_manager PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins/model_manager/lib"
)

# 复制 plugin.yaml 到构建树
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/plugin.yaml
    ${CMAKE_BINARY_DIR}/plugins/model_manager/plugin.yaml
    COPYONLY
)
