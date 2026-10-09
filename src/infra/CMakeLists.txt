# 跨进程公共能力：执行合同、数据与基础工具。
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

add_library(dcp_json INTERFACE)
target_include_directories(dcp_json INTERFACE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(dcp_json INTERFACE nlohmann_json::nlohmann_json dcp::warnings)

add_subdirectory(protocol)

add_library(dcp_data_store STATIC data/BlobStore.cpp data/DataDigest.cpp data/ProducerDataStore.cpp data/DataReadLease.cpp)
target_link_libraries(dcp_data_store PUBLIC dcp_execution_contract PRIVATE dcp::identity dcp::log OpenSSL::Crypto dcp::warnings)

add_library(dcp_data_transport STATIC data/DataRpc.cpp data/DataClient.cpp)
target_link_libraries(dcp_data_transport PUBLIC dcp_data_store dcp_protocol_data_v4 PRIVATE dcp_execution_codec dcp::brpc dcp::identity dcp::net dcp::log dcp::warnings)
