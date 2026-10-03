dcp_add_gtest(dcp_environment_reader_test
    SOURCES unit/EnvironmentReaderTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_environment dcp_identity netCDF::netcdf
)
target_compile_definitions(dcp_environment_reader_test PRIVATE
    DCP_ENVIRONMENT_DATA_DIRECTORY="${PROJECT_SOURCE_DIR}/data")
