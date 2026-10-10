dcp_add_gtest(dcp_transport_execution_v6_codec_test
    MODULE transport LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/transport/unit/ExecutionV6CodecTest.cpp
    LIBS dcp_execution_codec dcp::identity
)
