# 与业务无关的配置、日志、身份和端点基础工具。
configure_file("${PROJECT_SOURCE_DIR}/cmake/DcpRuntimeBuildInfo.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/RuntimeBuildInfo.h" @ONLY)
add_library(dcp_config STATIC config/YamlReader.cpp config/RuntimeCompatibility.cpp)
add_library(dcp::config ALIAS dcp_config)
target_include_directories(dcp_config PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>" "$<INSTALL_INTERFACE:include>"
    PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(dcp_config PUBLIC dcp::yaml_cpp nlohmann_json::nlohmann_json PRIVATE dcp::warnings)

add_library(dcp_process_identity STATIC process/ProcessIdentity.cpp)
add_library(dcp::process_identity ALIAS dcp_process_identity)
target_include_directories(dcp_process_identity PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>" "$<INSTALL_INTERFACE:include>")
target_link_libraries(dcp_process_identity PRIVATE dcp::warnings)

add_library(dcp_log STATIC log/LogConfig.cpp)
add_library(dcp::log ALIAS dcp_log)
target_include_directories(dcp_log PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>" "$<INSTALL_INTERFACE:include>")
target_link_libraries(dcp_log PUBLIC dcp::spdlog PRIVATE dcp_config dcp::warnings)

add_library(dcp_net STATIC net/Endpoint.cpp)
add_library(dcp::net ALIAS dcp_net)
target_include_directories(dcp_net PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>" "$<INSTALL_INTERFACE:include>")
target_link_libraries(dcp_net PRIVATE dcp::warnings)

add_library(dcp_identity STATIC identity/Uuid.cpp)
add_library(dcp::identity ALIAS dcp_identity)
target_include_directories(dcp_identity PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>" "$<INSTALL_INTERFACE:include>")
target_link_libraries(dcp_identity PRIVATE stduuid::stduuid dcp::file dcp::warnings)
set_target_properties(dcp_identity PROPERTIES POSITION_INDEPENDENT_CODE ON)

# 文件资源与摘要独立于业务合同。
add_library(dcp_file INTERFACE)
add_library(dcp::file ALIAS dcp_file)
target_include_directories(dcp_file INTERFACE "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>" "$<INSTALL_INTERFACE:include>")
target_link_libraries(dcp_file INTERFACE dcp::warnings)

add_library(dcp_crypto STATIC crypto/Sha256.cpp)
add_library(dcp::crypto ALIAS dcp_crypto)
target_include_directories(dcp_crypto PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>" "$<INSTALL_INTERFACE:include>")
target_link_libraries(dcp_crypto PRIVATE OpenSSL::Crypto dcp::warnings)
set_target_properties(dcp_crypto PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(dcp_storage STATIC storage/FileStore.cpp)
add_library(dcp::storage ALIAS dcp_storage)
target_include_directories(dcp_storage PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>" "$<INSTALL_INTERFACE:include>")
target_link_libraries(dcp_storage PRIVATE dcp::file dcp::identity dcp::log dcp::warnings)

add_library(dcp_payload STATIC payload/Payload.cpp)
add_library(dcp::payload ALIAS dcp_payload)
target_include_directories(dcp_payload PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>" "$<INSTALL_INTERFACE:include>")
target_link_libraries(dcp_payload PUBLIC dcp::storage PRIVATE dcp::identity dcp::warnings)

# 有状态进程监督基础能力，不传播给业务值目标。
find_package(Threads REQUIRED)
add_library(dcp_managed_process STATIC process/ManagedProcess.cpp process/ConsoleCapture.cpp)
add_library(dcp::managed_process ALIAS dcp_managed_process)
target_include_directories(dcp_managed_process PUBLIC "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>" "$<INSTALL_INTERFACE:include>")
target_link_libraries(dcp_managed_process PUBLIC nlohmann_json::nlohmann_json
    PRIVATE dcp::process_identity dcp::crypto dcp::file Threads::Threads dcp::warnings)

if(DCP_BUILD_PLATFORM)
add_executable(dcp_process_signal process/ProcessSignalMain.cpp)
target_link_libraries(dcp_process_signal PRIVATE dcp::process_identity dcp::file nlohmann_json::nlohmann_json dcp::brpc dcp::warnings)
set_target_properties(dcp_process_signal PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
endif()
