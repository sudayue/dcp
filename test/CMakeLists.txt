# ------------------------
# 测试注册与分类
# ------------------------

find_program(DCP_PYTHON3_EXECUTABLE NAMES python3)
if(NOT DCP_PYTHON3_EXECUTABLE OR NOT EXISTS "${DCP_PYTHON3_EXECUTABLE}")
    message(FATAL_ERROR "BUILD_TESTING=ON 必须提供可用的 python3，不能缩小测试集合")
endif()

set(DCP_TEST_MODULES contracts infra transport platform plugin_framework model scripts fast_acoustic)
set(DCP_TEST_LAYERS unit integration system)

function(dcp_label_test test_name module layer)
    list(FIND DCP_TEST_MODULES "${module}" module_index)
    list(FIND DCP_TEST_LAYERS "${layer}" layer_index)
    if(module_index EQUAL -1 OR layer_index EQUAL -1)
        message(FATAL_ERROR "Invalid test classification for ${test_name}: ${module}/${layer}")
    endif()
    set_tests_properties(${test_name} PROPERTIES LABELS "module:${module};layer:${layer}")
endfunction()

function(dcp_add_script_test)
    cmake_parse_arguments(DCP_SCRIPT "RUN_SERIAL" "NAME;TIMEOUT;MODULE;LAYER" "COMMAND;BUILD_TARGETS" ${ARGN})
    if(NOT DCP_SCRIPT_NAME OR NOT DCP_SCRIPT_COMMAND OR NOT DCP_SCRIPT_MODULE OR NOT DCP_SCRIPT_LAYER)
        message(FATAL_ERROR "dcp_add_script_test requires NAME, COMMAND, MODULE and LAYER")
    endif()
    # 显式未构建的组件不注册其消费者测试；请求空集合由测试入口报错。
    foreach(target IN LISTS DCP_SCRIPT_BUILD_TARGETS)
        if(target MATCHES "^dcp_platform" AND NOT DCP_BUILD_PLATFORM)
            return()
        endif()
        if(target MATCHES "^dcp_(model|test_algo)$" AND NOT "model" IN_LIST DCP_PLUGINS)
            return()
        endif()
        if(target MATCHES "^dcp_fast_acoustic" AND NOT "acoustic" IN_LIST DCP_PLUGINS)
            return()
        endif()
    endforeach()
    add_test(NAME ${DCP_SCRIPT_NAME} COMMAND ${DCP_SCRIPT_COMMAND})
    set_tests_properties(${DCP_SCRIPT_NAME} PROPERTIES SKIP_RETURN_CODE 77)
    dcp_label_test(${DCP_SCRIPT_NAME} ${DCP_SCRIPT_MODULE} ${DCP_SCRIPT_LAYER})
    if(DCP_SCRIPT_BUILD_TARGETS)
        set_tests_properties(${DCP_SCRIPT_NAME} PROPERTIES DCP_BUILD_TARGETS "${DCP_SCRIPT_BUILD_TARGETS}")
    endif()
    if(DCP_SCRIPT_TIMEOUT)
        set_tests_properties(${DCP_SCRIPT_NAME} PROPERTIES TIMEOUT ${DCP_SCRIPT_TIMEOUT})
    endif()
    if(DCP_SCRIPT_RUN_SERIAL)
        set_tests_properties(${DCP_SCRIPT_NAME} PROPERTIES RUN_SERIAL TRUE)
    endif()
endfunction()

if(DCP_PYTHON3_EXECUTABLE)
    dcp_add_script_test(
        NAME dcp_scripts_plugin_sdk_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/test/scripts/test_plugin_sdk.py
            --build-dir ${PROJECT_BINARY_DIR}
        BUILD_TARGETS dcp_plugin_application dcp_plugin_json_input dcp_plugin_input_snapshot dcp_plugin_log
        MODULE scripts LAYER integration TIMEOUT 120
    )
    dcp_add_script_test(
        NAME dcp_scripts_proto_generation_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_proto_generation.py
        MODULE scripts LAYER unit TIMEOUT 90
    )
    dcp_add_script_test(
        NAME dcp_scripts_build_delivery_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_build_delivery.py
        MODULE scripts LAYER integration TIMEOUT 90
    )
    dcp_add_script_test(
        NAME dcp_scripts_verify_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_verify.py
        MODULE scripts LAYER unit TIMEOUT 60
    )
    dcp_add_script_test(
        NAME dcp_scripts_target_dependencies_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_target_dependencies.py
        MODULE scripts LAYER unit TIMEOUT 30
    )
    dcp_add_script_test(
        NAME dcp_scripts_plugin_db_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_generate_plugin_db.py
        MODULE scripts LAYER unit TIMEOUT 60
    )
    dcp_add_script_test(
        NAME dcp_scripts_dcpctl_status_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_dcpctl_status.py
        BUILD_TARGETS dcp_platform dcp_model dcp_fast_acoustic_plugin
        MODULE scripts LAYER integration TIMEOUT 30
    )
    dcp_add_script_test(
        NAME dcp_scripts_managed_recovery_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_managed_recovery.py --build-dir ${PROJECT_BINARY_DIR}
        BUILD_TARGETS dcp_platform dcp_model dcp_process_signal dcp_test_algo
        MODULE scripts LAYER system TIMEOUT 150
    )
    dcp_add_script_test(
        NAME dcp_scripts_offline_verify_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_offline_verify.py
        MODULE scripts LAYER unit TIMEOUT 60
    )
    dcp_add_script_test(
        NAME dcp_scripts_offline_bootstrap_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_offline_bootstrap.py
        # 完整外部工具负例集合实测超过 60 秒；保留有界超时并为受限环境留出余量。
        MODULE scripts LAYER unit TIMEOUT 120
    )
    dcp_add_script_test(
        NAME dcp_scripts_prepare_offline_bundle_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_prepare_offline_bundle.py
        MODULE scripts LAYER unit TIMEOUT 60
    )
    dcp_add_script_test(
        NAME dcp_scripts_dev_entrypoints_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_dev_entrypoints.py
        MODULE scripts LAYER unit)
    dcp_add_script_test(
        NAME dcp_scripts_start_stop_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_start_stop.py
        BUILD_TARGETS dcp_platform dcp_model dcp_fast_acoustic_plugin
        MODULE scripts LAYER integration TIMEOUT 30
    )
    dcp_add_script_test(
        NAME dcp_scripts_plugin_transfer_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_plugin_transfer.py
        MODULE scripts LAYER integration TIMEOUT 60
    )
    dcp_add_script_test(
        NAME dcp_scripts_package_install_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_package_install.py
        # 含独立 CMake/文件事务夹具，完整集合实测接近 120 秒；不调整生产期限。
        MODULE scripts LAYER system TIMEOUT 180 RUN_SERIAL
    )
    dcp_add_script_test(
        NAME dcp_scripts_watchdog_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_watchdog.py
        MODULE scripts LAYER integration TIMEOUT 90
    )
    dcp_add_script_test(
        NAME dcp_scripts_python_compat_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_python_compat.py
        MODULE scripts LAYER unit TIMEOUT 30
    )
    foreach(name watchdog_resources)
        dcp_add_script_test(
            NAME dcp_scripts_${name}_test
            COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_${name}.py
            MODULE scripts LAYER unit TIMEOUT 30
        )
    endforeach()
    dcp_add_script_test(
        NAME dcp_scripts_process_groups_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_process_groups.py
        MODULE scripts LAYER integration TIMEOUT 90
    )
    dcp_add_script_test(
        NAME dcp_scripts_dcpctl_output_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_dcpctl_output.py
        MODULE scripts LAYER unit)
    dcp_add_script_test(
        NAME dcp_scripts_deployment_control_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_deployment_control.py
        MODULE scripts LAYER integration TIMEOUT 60
    )
    dcp_add_script_test(
        NAME dcp_scripts_component_packages_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_component_packages.py --build-dir ${PROJECT_BINARY_DIR}
        BUILD_TARGETS dcp_platform dcp_fast_acoustic_plugin dcp_model dcp_process_signal dcp_test_algo
        MODULE scripts LAYER system TIMEOUT 360 RUN_SERIAL
    )
else()
    message(FATAL_ERROR "启用测试时不能缺少 python3")
endif()

find_package(GTest REQUIRED)
if("acoustic" IN_LIST DCP_PLUGINS)
    find_package(tinycbor CONFIG REQUIRED)
endif()
if(GTest_FOUND)
    # 人工 Release 性能证据：不注册到 CTest，避免共享 CI 使用易抖动的绝对耗时断言。
    if(DCP_BUILD_PLATFORM)
    add_executable(dcp_route_index_benchmark performance/RouteSelectionBenchmark.cpp)
    target_include_directories(dcp_route_index_benchmark PRIVATE ${PROJECT_SOURCE_DIR}/src/platform ${PROJECT_SOURCE_DIR}/test)
    target_link_libraries(dcp_route_index_benchmark PRIVATE dcp_platform_execution dcp::brpc dcp::spdlog dcp::warnings)

    add_executable(dcp_platform_node_route_index_benchmark performance/MasterRouteSelectionBenchmark.cpp)
    target_include_directories(dcp_platform_node_route_index_benchmark PRIVATE ${PROJECT_SOURCE_DIR}/src/platform ${PROJECT_SOURCE_DIR}/test)
    target_link_libraries(dcp_platform_node_route_index_benchmark PRIVATE dcp_platform_node dcp::brpc dcp::spdlog dcp::warnings)

    endif()

    function(dcp_add_gtest target_name)
        cmake_parse_arguments(DCP_TEST "" "MODULE;LAYER" "SOURCES;INCLUDES;LIBS" ${ARGN})
        add_executable(${target_name} ${DCP_TEST_SOURCES})
        target_include_directories(${target_name} PRIVATE ${PROJECT_SOURCE_DIR}/test)
        if(DCP_TEST_INCLUDES)
            target_include_directories(${target_name} PRIVATE ${DCP_TEST_INCLUDES})
        endif()
        target_link_libraries(${target_name} PRIVATE ${DCP_TEST_LIBS} GTest::gtest GTest::gtest_main dcp::warnings)
        add_test(NAME ${target_name} COMMAND ${target_name})
        set_tests_properties(${target_name} PROPERTIES DCP_BUILD_TARGETS ${target_name})

        if(NOT DCP_TEST_MODULE OR NOT DCP_TEST_LAYER)
            message(FATAL_ERROR "测试必须显式登记 MODULE 和 LAYER：${target_name}")
        endif()
        dcp_label_test(${target_name} ${DCP_TEST_MODULE} ${DCP_TEST_LAYER})
    endfunction()

    if(DCP_BUILD_PLATFORM AND "model" IN_LIST DCP_PLUGINS)
    dcp_add_script_test(
        NAME dcp_http_e2e_test
        COMMAND bash ${PROJECT_SOURCE_DIR}/test/scripts/test_http_e2e.sh --build-dir ${PROJECT_BINARY_DIR}
        BUILD_TARGETS dcp_platform dcp_model dcp_test_algo
        MODULE platform LAYER system TIMEOUT 90
    )
    set_tests_properties(dcp_http_e2e_test PROPERTIES LABELS "module:platform;layer:system;suite:http-e2e")

    dcp_add_script_test(
        NAME dcp_platform_multi_node_e2e_test
        COMMAND bash ${PROJECT_SOURCE_DIR}/test/scripts/test_multi_worker_e2e.sh --build-dir ${PROJECT_BINARY_DIR}
        BUILD_TARGETS dcp_platform dcp_model dcp_test_algo
        MODULE platform LAYER system TIMEOUT 120
    )
    set_tests_properties(dcp_platform_multi_node_e2e_test PROPERTIES LABELS "module:platform;layer:system;suite:http-e2e")

    dcp_add_script_test(
        NAME dcp_platform_combined_e2e_test
        COMMAND bash ${PROJECT_SOURCE_DIR}/test/scripts/test_standalone_e2e.sh --build-dir ${PROJECT_BINARY_DIR}
        BUILD_TARGETS dcp_platform dcp_model dcp_test_algo
        MODULE platform LAYER system TIMEOUT 60
    )

    dcp_add_script_test(
        NAME dcp_platform_combined_remote_e2e_test
        COMMAND bash ${PROJECT_SOURCE_DIR}/test/scripts/test_standalone_e2e.sh --build-dir ${PROJECT_BINARY_DIR}
            --mode combined_remote --workers 2
        BUILD_TARGETS dcp_platform dcp_model dcp_test_algo
        MODULE platform LAYER system TIMEOUT 120
    )

    endif()

    add_subdirectory(contracts)
    add_subdirectory(infra)
    add_subdirectory(transport)
    add_subdirectory(plugins)
    if(DCP_BUILD_PLATFORM)
        add_subdirectory(platform)
    endif()
    foreach(plugin IN LISTS DCP_PLUGINS)
        add_subdirectory("${PROJECT_SOURCE_DIR}/plugins/${plugin}/test" "${CMAKE_CURRENT_BINARY_DIR}/plugins-${plugin}")
    endforeach()

    if(DCP_PYTHON3_EXECUTABLE)
        dcp_add_script_test(
            NAME dcp_scripts_run_tests_suites_test
            COMMAND ${DCP_PYTHON3_EXECUTABLE}
                    ${PROJECT_SOURCE_DIR}/test/scripts/test_run_tests_suites.py
                    --source-dir ${PROJECT_SOURCE_DIR}
                    --build-dir ${PROJECT_BINARY_DIR}
            MODULE scripts LAYER unit TIMEOUT 30
        )
    endif()
else()
    message(FATAL_ERROR "启用测试时不能缺少 GTest")
endif()
