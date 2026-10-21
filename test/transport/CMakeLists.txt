dcp_add_gtest(dcp_transport_execution_codec_test
    MODULE transport LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/transport/unit/ExecutionCodecTest.cpp
    LIBS dcp_execution_codec dcp_task_runtime dcp_protocol_task_execution dcp::identity
)

dcp_add_gtest(dcp_transport_task_invocation_client_test
    MODULE transport LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/transport/integration/TaskInvocationClientTest.cpp
    LIBS dcp_execution_client dcp_execution_codec dcp::identity dcp::brpc)
set_tests_properties(dcp_transport_task_invocation_client_test PROPERTIES TIMEOUT 30)

dcp_compile_proto(task_stream_test "${CMAKE_CURRENT_SOURCE_DIR}/protocol/task_stream_test.proto")
dcp_add_protocol_library(dcp_test_task_stream_protocol SOURCES ${DCP_task_stream_test_PROTO_SRCS})
dcp_add_gtest(dcp_transport_task_stream_test
    MODULE transport LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/transport/integration/TaskStreamTest.cpp
    LIBS dcp_task_stream dcp_test_task_stream_protocol dcp_protocol_task_execution dcp_execution_codec dcp::identity dcp::brpc)
set_tests_properties(dcp_transport_task_stream_test PROPERTIES TIMEOUT 40)
dcp_add_gtest(dcp_transport_direct_delivery_stream_test
    MODULE transport LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/transport/integration/DirectDeliveryStreamTest.cpp
    LIBS dcp_task_stream dcp_test_task_stream_protocol dcp_protocol_task_execution dcp_execution_codec dcp::identity dcp::brpc)
set_tests_properties(dcp_transport_direct_delivery_stream_test PROPERTIES TIMEOUT 40)
