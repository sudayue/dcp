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

dcp_add_gtest(dcp_prepared_field_executor_test MODULE acoustic LAYER integration
    SOURCES integration/PreparedFieldPluginTest.cpp ${DCP_ACOUSTIC_IMPLEMENTATION_SOURCES}
    INCLUDES ${PROJECT_SOURCE_DIR}/src/plugins/acoustic/include ${PROJECT_SOURCE_DIR}/src/plugins/acoustic/src
    LIBS dcp_prepared_field dcp_fastaf_bellhop_core dcp_plugin_application dcp::config dcp::crypto dcp::log
         nlohmann_json::nlohmann_json)
target_compile_definitions(dcp_prepared_field_executor_test PRIVATE
    DCP_ACOUSTIC_PLUGIN_VERSION="${PROJECT_VERSION}"
    DCP_PREPARED_FIELD_FIXTURE_DIRECTORY="${PROJECT_SOURCE_DIR}/test/prepared_field/reference")
dcp_add_gtest(dcp_prepared_field_snapshot_writer_test MODULE acoustic LAYER integration
    SOURCES integration/InputSnapshotWriterTest.cpp
            ${PROJECT_SOURCE_DIR}/src/plugins/acoustic/src/execution/InputSnapshotWriter.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/plugins/acoustic/include ${PROJECT_SOURCE_DIR}/src/plugins/acoustic/src
    LIBS dcp::crypto dcp::log Threads::Threads)

add_executable(dcp_prepared_field_http_consumer EXCLUDE_FROM_ALL
    ${PROJECT_SOURCE_DIR}/examples/prepared_field/HttpClientMain.cpp)
target_link_libraries(dcp_prepared_field_http_consumer PRIVATE
    httplib::httplib nlohmann_json::nlohmann_json dcp::warnings)
dcp_add_script_test(NAME dcp_prepared_field_http_consumer_contract_test
    COMMAND ${DCP_PYTHON3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/system/test_http_consumer_contract.py
        --consumer $<TARGET_FILE:dcp_prepared_field_http_consumer>
    BUILD_TARGETS dcp_prepared_field_http_consumer MODULE acoustic LAYER system TIMEOUT 60)

foreach(topology combined control_execution multi_node)
    dcp_add_script_test(NAME dcp_prepared_field_http_${topology}_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/system/test_prepared_field_http.py
            --platform $<TARGET_FILE:dcp_platform> --plugin $<TARGET_FILE:dcp_acoustic>
            --consumer $<TARGET_FILE:dcp_prepared_field_http_consumer> --topology ${topology}
            --reference $<TARGET_FILE:dcp_prepared_field_local_reference>
        BUILD_TARGETS dcp_platform dcp_acoustic dcp_prepared_field_http_consumer dcp_prepared_field_local_reference
        MODULE acoustic LAYER system TIMEOUT 120)
endforeach()
