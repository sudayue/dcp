# 已准备断面正式实现及普通 HTTP 消费者验证。
find_package(Threads REQUIRED)
dcp_add_gtest(dcp_fast_acoustic_core_test MODULE fast_acoustic LAYER unit
    SOURCES unit/FastAcousticTest.cpp LIBS dcp_fast_acoustic_core)
target_compile_definitions(dcp_fast_acoustic_core_test PRIVATE
    DCP_FASTAF_FIXTURE_PATH="${PROJECT_SOURCE_DIR}/test/FastAcoustic/reference/Request.json")
dcp_add_gtest(dcp_fast_acoustic_thread_pool_test MODULE fast_acoustic LAYER unit
    SOURCES unit/ThreadPoolTest.cpp LIBS dcp_fast_acoustic_core)
add_executable(dcp_fast_acoustic_local_reference EXCLUDE_FROM_ALL reference/FastAcousticReferenceMain.cpp)
target_link_libraries(dcp_fast_acoustic_local_reference PRIVATE dcp_fast_acoustic_core dcp::warnings)
dcp_add_script_test(NAME dcp_scripts_prepare_fastaf_source_test
    COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_prepare_fastaf_source.py
    MODULE scripts LAYER unit TIMEOUT 60)
dcp_add_gtest(dcp_fast_acoustic_result_test MODULE fast_acoustic LAYER unit
    SOURCES unit/FastAcousticResultTest.cpp
            ${PROJECT_SOURCE_DIR}/src/plugins/FastAcoustic/src/execution/FastAcousticResult.cpp
    INCLUDES ${PROJECT_SOURCE_DIR}/src/plugins/FastAcoustic/src)

dcp_add_gtest(dcp_fast_acoustic_executor_test MODULE fast_acoustic LAYER integration
    SOURCES integration/FastAcousticPluginTest.cpp ${DCP_FAST_ACOUSTIC_IMPLEMENTATION_SOURCES}
    INCLUDES ${PROJECT_SOURCE_DIR}/src/plugins/FastAcoustic/include ${PROJECT_SOURCE_DIR}/src/plugins/FastAcoustic/src
    LIBS dcp_fast_acoustic_core dcp_plugin_application dcp::config dcp::crypto dcp::log
         nlohmann_json::nlohmann_json)
target_compile_definitions(dcp_fast_acoustic_executor_test PRIVATE
    DCP_FAST_ACOUSTIC_PLUGIN_VERSION="${PROJECT_VERSION}"
    DCP_FAST_ACOUSTIC_FIXTURE_DIRECTORY="${PROJECT_SOURCE_DIR}/test/FastAcoustic/reference")

set(DCP_FAST_ACOUSTIC_HTTP_CONSUMER ${PROJECT_SOURCE_DIR}/examples/FastAcoustic/HttpClientMain.py)

# 超时和结果过期场景使用正式应用与代码内的短测试策略，生产 YAML 只接受部署字段。
add_executable(dcp_platform_timing_fixture EXCLUDE_FROM_ALL
    ${PROJECT_SOURCE_DIR}/test/platform/application/system/PlatformTimingMain.cpp)
target_link_libraries(dcp_platform_timing_fixture PRIVATE
    dcp_platform_application dcp::config dcp::log dcp::brpc dcp::warnings)
dcp_add_script_test(NAME dcp_fast_acoustic_http_consumer_contract_test
    COMMAND ${DCP_PYTHON3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/system/test_http_consumer_contract.py
        --consumer ${DCP_FAST_ACOUSTIC_HTTP_CONSUMER}
    MODULE fast_acoustic LAYER system TIMEOUT 60)

foreach(topology combined control_execution multi_node)
    dcp_add_script_test(NAME dcp_fast_acoustic_http_${topology}_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/system/test_fast_acoustic_http.py
            --platform $<TARGET_FILE:dcp_platform_timing_fixture> --plugin $<TARGET_FILE:dcp_fast_acoustic_plugin>
            --consumer ${DCP_FAST_ACOUSTIC_HTTP_CONSUMER} --topology ${topology} --check-timing
            --reference $<TARGET_FILE:dcp_fast_acoustic_local_reference>
        BUILD_TARGETS dcp_platform_timing_fixture dcp_fast_acoustic_plugin dcp_fast_acoustic_local_reference
        MODULE fast_acoustic LAYER system TIMEOUT 120)
endforeach()
