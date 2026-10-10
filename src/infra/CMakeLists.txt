# 与业务无关的配置、日志、身份和端点基础工具。
add_library(dcp_config STATIC config/YamlReader.cpp)
add_library(dcp::config ALIAS dcp_config)
target_include_directories(dcp_config PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(dcp_config PUBLIC dcp::yaml_cpp PRIVATE dcp::warnings)

add_library(dcp_log STATIC log/LogConfig.cpp)
add_library(dcp::log ALIAS dcp_log)
target_include_directories(dcp_log PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(dcp_log PUBLIC dcp::spdlog PRIVATE dcp_config dcp::warnings)

add_library(dcp_net STATIC net/Endpoint.cpp)
add_library(dcp::net ALIAS dcp_net)
target_include_directories(dcp_net PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(dcp_net PRIVATE dcp::warnings)

add_library(dcp_identity STATIC identity/Uuid.cpp)
add_library(dcp::identity ALIAS dcp_identity)
target_include_directories(dcp_identity PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(dcp_identity PRIVATE stduuid::stduuid dcp::warnings)
set_target_properties(dcp_identity PROPERTIES POSITION_INDEPENDENT_CODE ON)
