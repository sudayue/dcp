dcp_add_gtest(dcp_environment_reader_test
    MODULE environment LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/modules/environment/unit/EnvironmentReaderTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_environment dcp_identity netCDF::netcdf
)
target_link_options(dcp_environment_reader_test PRIVATE "-Wl,--wrap=nc_get_vara_double")
target_compile_definitions(dcp_environment_reader_test PRIVATE
    DCP_ENVIRONMENT_DATA_DIRECTORY="${PROJECT_SOURCE_DIR}/data")

# 独立消费者仅使用 environment 公开根；不借用环境实现、声学或 NetCDF 编译头。
dcp_add_gtest(dcp_environment_public_header_test
    MODULE environment LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/modules/environment/unit/EnvironmentPublicHeaderTest.cpp
    LIBS dcp_environment
)
dcp_add_gtest(dcp_environment_native_session_test
    MODULE environment LAYER unit
    SOURCES ${PROJECT_SOURCE_DIR}/test/modules/environment/unit/EnvironmentNativeSessionTest.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/test
    LIBS dcp_environment dcp_identity netCDF::netcdf
)

# 供仓库外 SDK 安装消费者复用同一测试夹具；不安装到生产组件。
add_executable(dcp_environment_fixture_tool EXCLUDE_FROM_ALL ${PROJECT_SOURCE_DIR}/test/support/EnvironmentFixtureMain.cpp)
target_include_directories(dcp_environment_fixture_tool PRIVATE ${PROJECT_SOURCE_DIR}/test)
target_link_libraries(dcp_environment_fixture_tool PRIVATE dcp_environment dcp_identity netCDF::netcdf dcp::warnings)
