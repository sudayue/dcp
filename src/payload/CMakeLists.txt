# 本地载荷所有权与文件存储；不依赖任何通信实现。
add_library(dcp_payload STATIC FileStore.cpp Payload.cpp Sha256.cpp)
target_include_directories(dcp_payload PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(dcp_payload PUBLIC dcp_execution_contract PRIVATE dcp::identity dcp::log OpenSSL::Crypto dcp::warnings)
