# 已准备断面正式实现及普通 HTTP 消费者验证。
find_package(Threads REQUIRED)
dcp_add_gtest(dcp_prepared_field_fastacoustic_test MODULE acoustic LAYER unit
    SOURCES unit/FastAcousticTest.cpp LIBS dcp_fastaf_bellhop_core)
target_compile_definitions(dcp_prepared_field_fastacoustic_test PRIVATE
    DCP_FASTAF_FIXTURE_PATH="${PROJECT_SOURCE_DIR}/test/prepared_field/reference/Request.json")
dcp_add_gtest(dcp_prepared_field_thread_pool_test MODULE acoustic LAYER unit
    SOURCES unit/ThreadPoolTest.cpp LIBS dcp_fastaf_bellhop_core)
add_executable(dcp_prepared_field_local_reference EXCLUDE_FROM_ALL reference/FastAcousticReferenceMain.cpp)
target_link_libraries(dcp_prepared_field_local_reference PRIVATE dcp_fastaf_bellhop_core dcp::warnings)
dcp_add_script_test(NAME dcp_scripts_prepare_fastaf_source_test
    COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_prepare_fastaf_source.py
    MODULE scripts LAYER unit TIMEOUT 60)
dcp_add_gtest(dcp_prepared_field_wire_format_test MODULE acoustic LAYER unit
    SOURCES unit/FieldWireFormatTest.cpp LIBS dcp_prepared_field)
