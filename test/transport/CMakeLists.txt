dcp_add_gtest(dcp_transport_execution_codec_test
    MODULE transport LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/transport/unit/ExecutionCodecTest.cpp
    LIBS dcp_execution_codec dcp_protocol_task_execution_v10 dcp::identity
)

dcp_compile_proto(task_stream_test "${CMAKE_CURRENT_SOURCE_DIR}/protocol/task_stream_test.proto")
dcp_add_protocol_library(dcp_test_task_stream_protocol SOURCES ${DCP_task_stream_test_PROTO_SRCS})
dcp_add_gtest(dcp_transport_task_stream_test
    MODULE transport LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/transport/integration/TaskStreamTest.cpp
    LIBS dcp_task_stream dcp_test_task_stream_protocol dcp_protocol_task_execution_messages_v10 dcp_execution_codec dcp::identity dcp::brpc)
set_tests_properties(dcp_transport_task_stream_test PROPERTIES TIMEOUT 40)
dcp_add_gtest(dcp_transport_subscription_stream_test
    MODULE transport LAYER integration
    SOURCES ${PROJECT_SOURCE_DIR}/test/transport/integration/SubscriptionStreamTest.cpp
    LIBS dcp_task_stream dcp_test_task_stream_protocol dcp_protocol_task_execution_messages_v10 dcp_execution_codec dcp::identity dcp::brpc)
set_tests_properties(dcp_transport_subscription_stream_test PROPERTIES TIMEOUT 40)
