dcp_add_gtest(dcp_data_producer_store_test
    MODULE data LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/data/unit/ProducerDataStoreTest.cpp
    LIBS dcp_data_store dcp::identity)

dcp_add_gtest(dcp_data_read_lease_test
    MODULE data LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/data/unit/DataReadLeaseTest.cpp
    LIBS dcp_data_store dcp::identity
)
