dcp_add_gtest(dcp_payload_file_store_test
    MODULE payload LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/payload/unit/PayloadTest.cpp
    LIBS dcp_payload dcp::identity)
