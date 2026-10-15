# 与业务无关的配置、日志、身份和端点基础工具。
find_package(Threads REQUIRED)
add_library(dcp_config STATIC config/YamlReader.cpp)
add_library(dcp::config ALIAS dcp_config)
target_include_directories(dcp_config PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(dcp_config PUBLIC dcp::yaml_cpp PRIVATE dcp::warnings)

add_library(dcp_startup_readiness STATIC process/StartupReadiness.cpp)
add_library(dcp::startup_readiness ALIAS dcp_startup_readiness)
target_include_directories(dcp_startup_readiness PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(dcp_startup_readiness PRIVATE dcp::file Threads::Threads dcp::warnings)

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

# 文件资源与摘要独立于业务合同。
add_library(dcp_file INTERFACE)
add_library(dcp::file ALIAS dcp_file)
target_include_directories(dcp_file INTERFACE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(dcp_file INTERFACE dcp::warnings)

add_library(dcp_crypto STATIC crypto/Sha256.cpp)
add_library(dcp::crypto ALIAS dcp_crypto)
target_include_directories(dcp_crypto PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(dcp_crypto PRIVATE OpenSSL::Crypto dcp::warnings)
set_target_properties(dcp_crypto PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(dcp_storage STATIC storage/FileStore.cpp)
add_library(dcp::storage ALIAS dcp_storage)
target_include_directories(dcp_storage PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(dcp_storage PRIVATE dcp::file dcp::crypto dcp::identity dcp::log dcp::warnings)

add_library(dcp_payload STATIC payload/Payload.cpp)
add_library(dcp::payload ALIAS dcp_payload)
target_include_directories(dcp_payload PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(dcp_payload PUBLIC dcp::storage PRIVATE dcp::crypto dcp::identity dcp::warnings)
