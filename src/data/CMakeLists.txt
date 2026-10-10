# 共用数据运行能力；状态和通信分别编译。
add_library(dcp_data_store STATIC DataFailure.cpp BlobStore.cpp DataDigest.cpp ProducerDataStore.cpp DataReadLease.cpp)
target_link_libraries(dcp_data_store PUBLIC dcp_execution_contract PRIVATE dcp::identity dcp::log OpenSSL::Crypto dcp::warnings)

add_library(dcp_data_transport STATIC DataProducerRpc.cpp DataClient.cpp DataRpcCodec.cpp)
target_link_libraries(dcp_data_transport PUBLIC dcp_data_store dcp_protocol_data_v7 PRIVATE dcp_execution_codec dcp::brpc dcp::identity dcp::net dcp::log dcp::warnings)
