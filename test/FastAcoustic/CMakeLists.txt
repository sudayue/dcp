# 已准备断面正式实现及普通 HTTP 消费者验证。
find_package(Threads REQUIRED)
dcp_add_gtest(dcp_fast_acoustic_core_test MODULE fast_acoustic LAYER unit
    SOURCES unit/FastAcousticTest.cpp LIBS dcp_fast_acoustic_core)
target_compile_definitions(dcp_fast_acoustic_core_test PRIVATE
    DCP_FASTAF_FIXTURE_PATH="${PROJECT_SOURCE_DIR}/test/FastAcoustic/reference/Request.json")
dcp_add_gtest(dcp_fast_acoustic_allocation_test MODULE fast_acoustic LAYER unit
    SOURCES unit/FastAcousticAllocationTest.cpp LIBS dcp_fast_acoustic_core)
dcp_add_gtest(dcp_fast_acoustic_thread_pool_test MODULE fast_acoustic LAYER unit
    SOURCES unit/ThreadPoolTest.cpp LIBS dcp_fast_acoustic_core)
dcp_add_gtest(dcp_fast_acoustic_executor_test MODULE fast_acoustic LAYER integration
    SOURCES integration/FastAcousticPluginTest.cpp ${DCP_FAST_ACOUSTIC_IMPLEMENTATION_SOURCES}
    INCLUDES ${PROJECT_SOURCE_DIR}/src/plugins/FastAcoustic
    LIBS dcp_fast_acoustic_core dcp_fast_acoustic_result_codec dcp_fast_acoustic_executor dcp_plugin_json_input dcp_plugin_input_snapshot dcp_plugin_application dcp::brpc dcp::config dcp::crypto dcp::log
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
            --long-ray-count "$<IF:$<CONFIG:Debug>,10000,1000000>"
            --full-reference $<TARGET_FILE:dcp_fast_acoustic_full_reference>
            --full-decoder $<TARGET_FILE:dcp_fast_acoustic_full_result_example>
        BUILD_TARGETS dcp_platform_timing_fixture dcp_fast_acoustic_plugin
            dcp_fast_acoustic_full_reference dcp_fast_acoustic_full_result_example
        MODULE fast_acoustic LAYER system TIMEOUT 120)
    set_tests_properties(dcp_fast_acoustic_http_${topology}_test PROPERTIES PROCESSORS 9)
endforeach()

# 默认TL与多结果分别验收，解码示例不链接执行宿主。
dcp_add_gtest(dcp_fast_acoustic_full_result_test MODULE fast_acoustic LAYER unit
    SOURCES unit/FullResultTest.cpp LIBS dcp_fast_acoustic_core dcp_fast_acoustic_result_codec dcp_fast_acoustic_executor)
target_compile_definitions(dcp_fast_acoustic_full_result_test PRIVATE
    DCP_FASTAF_FIXTURE_PATH="${PROJECT_SOURCE_DIR}/test/FastAcoustic/reference/Request.json")
add_executable(dcp_fast_acoustic_full_result_example EXCLUDE_FROM_ALL
    ${PROJECT_SOURCE_DIR}/examples/FastAcoustic/FullResultMain.cpp)
target_link_libraries(dcp_fast_acoustic_full_result_example PRIVATE dcp_fast_acoustic_result_codec nlohmann_json::nlohmann_json dcp::warnings)

add_executable(dcp_fast_acoustic_full_reference EXCLUDE_FROM_ALL reference/FullReferenceMain.cpp)
target_link_libraries(dcp_fast_acoustic_full_reference PRIVATE
    dcp_fast_acoustic_core dcp_fast_acoustic_result_codec dcp_fast_acoustic_executor dcp::warnings)

dcp_add_script_test(NAME dcp_fast_acoustic_full_consumer_contract_test
    COMMAND ${DCP_PYTHON3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/system/test_full_result_consumer.py
        --decoder $<TARGET_FILE:dcp_fast_acoustic_full_result_example>
    BUILD_TARGETS dcp_fast_acoustic_full_result_example
    MODULE fast_acoustic LAYER system TIMEOUT 60)

# 独立格式消费者只链接 codec，证明不传播原核、JSON 或宿主实现。
dcp_add_gtest(dcp_fast_acoustic_result_codec_test MODULE fast_acoustic LAYER unit
    SOURCES unit/AcousticResultCodecTest.cpp LIBS dcp_fast_acoustic_result_codec nlohmann_json::nlohmann_json)
target_compile_definitions(dcp_fast_acoustic_result_codec_test PRIVATE
    DCP_DAR1_FIXTURE_DIRECTORY="${PROJECT_SOURCE_DIR}/test/FastAcoustic/reference/dar1")

dcp_add_script_test(NAME dcp_fast_acoustic_postman_result_contract_test
    COMMAND ${DCP_PYTHON3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/system/test_postman_result_contract.py
    MODULE fast_acoustic LAYER system TIMEOUT 60)
