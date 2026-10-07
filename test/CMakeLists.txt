# ------------------------
# 测试注册与分类
# ------------------------
link_libraries(dcp::warnings)

find_program(DCP_PYTHON3_EXECUTABLE NAMES python3)
if(NOT DCP_PYTHON3_EXECUTABLE OR NOT EXISTS "${DCP_PYTHON3_EXECUTABLE}")
    message(FATAL_ERROR "BUILD_TESTING=ON 必须提供可用的 python3，不能缩小测试集合")
endif()

set(DCP_TEST_MODULES common master worker plugin standalone platform scripts acoustic environment)
set(DCP_TEST_LAYERS unit integration system)

function(dcp_infer_test_module test_name out_var)
    if(test_name MATCHES "^dcp_common_")
        set(module common)
    elseif(test_name MATCHES "^dcp_platform_")
        set(module platform)
    elseif(test_name MATCHES "^dcp_master_")
        set(module master)
    elseif(test_name MATCHES "^dcp_worker_")
        set(module worker)
    elseif(test_name MATCHES "^dcp_acoustic_")
        set(module acoustic)
    elseif(test_name MATCHES "^dcp_environment_")
        set(module environment)
    elseif(test_name MATCHES "^dcp_standalone_")
        set(module standalone)
    elseif(test_name MATCHES "^dcp_(plugin_|plugins_|model_|host_)")
        set(module plugin)
    else()
        message(FATAL_ERROR "Cannot infer test module from target name: ${test_name}")
    endif()
    set(${out_var} "${module}" PARENT_SCOPE)
endfunction()

function(dcp_infer_test_layer test_name sources out_var)
    set(layer "")
    foreach(source IN LISTS sources)
        if(source MATCHES "(^|/)unit/")
            set(candidate unit)
        elseif(source MATCHES "(^|/)integration/")
            set(candidate integration)
        elseif(source MATCHES "(^|/)system/")
            set(candidate system)
        else()
            continue()
        endif()
        if(layer AND NOT layer STREQUAL candidate)
            message(FATAL_ERROR "Test ${test_name} mixes test layers: ${layer}, ${candidate}")
        endif()
        set(layer "${candidate}")
    endforeach()
    if(NOT layer)
        message(FATAL_ERROR "Cannot infer test layer from sources of ${test_name}")
    endif()
    set(${out_var} "${layer}" PARENT_SCOPE)
endfunction()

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
    add_test(NAME ${DCP_SCRIPT_NAME} COMMAND ${DCP_SCRIPT_COMMAND})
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
        BUILD_TARGETS dcp_master dcp_worker dcp_standalone dcp_model dcp_acoustic_tl
        MODULE scripts LAYER integration TIMEOUT 30
    )
    dcp_add_script_test(
        NAME dcp_scripts_offline_verify_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_offline_verify.py
        MODULE scripts LAYER unit TIMEOUT 60
    )
    dcp_add_script_test(
        NAME dcp_scripts_dev_entrypoints_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_dev_entrypoints.py
        MODULE scripts LAYER unit)
    dcp_add_script_test(
        NAME dcp_scripts_start_stop_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_start_stop.py
        BUILD_TARGETS dcp_master dcp_worker dcp_standalone dcp_model dcp_acoustic_tl
        MODULE scripts LAYER integration TIMEOUT 30
    )
    dcp_add_script_test(
        NAME dcp_scripts_package_install_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_package_install.py
        MODULE scripts LAYER system TIMEOUT 120 RUN_SERIAL
    )
    dcp_add_script_test(
        NAME dcp_scripts_component_packages_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/test/scripts/test_component_packages.py --build-dir ${PROJECT_BINARY_DIR}
        BUILD_TARGETS dcp_master dcp_worker dcp_standalone dcp_acoustic_tl dcp_model dcp_plugin_probe dcp_acoustic_sdk dcp_test_algo
        MODULE scripts LAYER system TIMEOUT 360 RUN_SERIAL
    )
else()
    message(FATAL_ERROR "启用测试时不能缺少 python3")
endif()

find_package(GTest REQUIRED)
if(GTest_FOUND)
    # 人工 Release 性能证据：不注册到 CTest，避免共享 CI 使用易抖动的绝对耗时断言。
    add_executable(dcp_route_index_benchmark performance/RouteSelectionBenchmark.cpp)
    target_include_directories(dcp_route_index_benchmark PRIVATE ${PROJECT_SOURCE_DIR}/src/platform/worker)
    target_link_libraries(dcp_route_index_benchmark PRIVATE dcp_platform_runtime dcp::brpc dcp::spdlog)

    add_executable(dcp_master_route_index_benchmark performance/MasterRouteSelectionBenchmark.cpp)
    target_include_directories(dcp_master_route_index_benchmark PRIVATE ${PROJECT_SOURCE_DIR}/src/platform/master)
    target_link_libraries(dcp_master_route_index_benchmark PRIVATE dcp_platform_runtime dcp::brpc dcp::spdlog)

    function(dcp_add_gtest target_name)
        cmake_parse_arguments(DCP_TEST "" "" "SOURCES;INCLUDES;LIBS" ${ARGN})
        add_executable(${target_name} ${DCP_TEST_SOURCES})
        if(DCP_TEST_INCLUDES)
            target_include_directories(${target_name} PRIVATE ${DCP_TEST_INCLUDES})
        endif()
        target_link_libraries(${target_name} PRIVATE ${DCP_TEST_LIBS} GTest::gtest GTest::gtest_main)
        add_test(NAME ${target_name} COMMAND ${target_name})
        set_tests_properties(${target_name} PROPERTIES DCP_BUILD_TARGETS ${target_name})

        dcp_infer_test_module(${target_name} module)
        dcp_infer_test_layer(${target_name} "${DCP_TEST_SOURCES}" layer)
        dcp_label_test(${target_name} ${module} ${layer})
    endfunction()

    dcp_add_script_test(
        NAME dcp_http_e2e_test
        COMMAND bash ${PROJECT_SOURCE_DIR}/test/scripts/test_http_e2e.sh --build-dir ${PROJECT_BINARY_DIR}
        BUILD_TARGETS dcp_master dcp_worker dcp_model dcp_test_algo
        MODULE master LAYER system TIMEOUT 90
    )
    set_tests_properties(dcp_http_e2e_test PROPERTIES LABELS "module:master;layer:system;suite:http-e2e")

    dcp_add_script_test(
        NAME dcp_multi_worker_e2e_test
        COMMAND bash ${PROJECT_SOURCE_DIR}/test/scripts/test_multi_worker_e2e.sh --build-dir ${PROJECT_BINARY_DIR}
        BUILD_TARGETS dcp_master dcp_worker dcp_model dcp_test_algo
        MODULE master LAYER system TIMEOUT 120
    )
    set_tests_properties(dcp_multi_worker_e2e_test PROPERTIES LABELS "module:master;layer:system;suite:http-e2e")

    dcp_add_script_test(
        NAME dcp_standalone_e2e_test
        COMMAND bash ${PROJECT_SOURCE_DIR}/test/scripts/test_standalone_e2e.sh --build-dir ${PROJECT_BINARY_DIR}
        BUILD_TARGETS dcp_standalone dcp_model dcp_test_algo
        MODULE standalone LAYER system TIMEOUT 60
    )

    add_subdirectory(acoustic)
    add_subdirectory(environment)
    add_subdirectory(common)
    add_subdirectory(master)
    add_subdirectory(worker)
    add_subdirectory(plugins)
    add_subdirectory(standalone)
    add_subdirectory(platform)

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
