# ------------------------
# 测试目标（gtest）
# ------------------------
# 插件数据库 Schema / 基线数据 / 生成器测试（Python unittest，仅标准库）
find_program(DCP_PYTHON3_EXECUTABLE NAMES python3)
if(DCP_PYTHON3_EXECUTABLE)
    add_test(
        NAME dcp_scripts_plugin_db_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE}
                ${PROJECT_SOURCE_DIR}/test/scripts/test_generate_plugin_db.py
    )
    set_tests_properties(dcp_scripts_plugin_db_test PROPERTIES TIMEOUT 60)
    add_test(
        NAME dcp_scripts_dcpctl_status_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE}
                ${PROJECT_SOURCE_DIR}/test/scripts/test_dcpctl_status.py
    )
    set_tests_properties(dcp_scripts_dcpctl_status_test PROPERTIES TIMEOUT 30)
    add_test(
        NAME dcp_scripts_start_stop_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE}
                ${PROJECT_SOURCE_DIR}/test/scripts/test_start_stop.py
    )
    set_tests_properties(dcp_scripts_start_stop_test PROPERTIES TIMEOUT 30)
    add_test(
        NAME dcp_scripts_package_install_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE}
                ${PROJECT_SOURCE_DIR}/test/scripts/test_package_install.py
    )
    set_tests_properties(dcp_scripts_package_install_test PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
    add_test(
        NAME dcp_scripts_remediation_v121_checker_test
        COMMAND ${DCP_PYTHON3_EXECUTABLE}
                ${PROJECT_SOURCE_DIR}/test/scripts/test_remediation_v121_checkers.py
    )
    set_tests_properties(dcp_scripts_remediation_v121_checker_test PROPERTIES TIMEOUT 30)
else()
    message(WARNING "python3 not found. dcp_scripts_plugin_db_test will not be registered.")
endif()

find_package(GTest QUIET)
if(GTest_FOUND)
    function(dcp_add_gtest target_name)
        cmake_parse_arguments(DCP_TEST "" "" "SOURCES;INCLUDES;LIBS" ${ARGN})
        add_executable(${target_name}
            ${DCP_TEST_SOURCES}
        )
        if(DCP_TEST_INCLUDES)
            target_include_directories(${target_name} PRIVATE
                ${DCP_TEST_INCLUDES}
            )
        endif()
        target_link_libraries(${target_name} PRIVATE
            ${DCP_TEST_LIBS}
            GTest::gtest
            GTest::gtest_main
        )
        add_test(NAME ${target_name} COMMAND ${target_name})
    endfunction()

    add_test(
        NAME dcp_http_e2e_test
        COMMAND bash ${PROJECT_SOURCE_DIR}/test/scripts/test_http_e2e.sh --build-dir ${PROJECT_BINARY_DIR}
    )
    set_tests_properties(dcp_http_e2e_test PROPERTIES TIMEOUT 90)

    add_test(
        NAME dcp_standalone_e2e_test
        COMMAND bash ${PROJECT_SOURCE_DIR}/test/scripts/test_standalone_e2e.sh --build-dir ${PROJECT_BINARY_DIR}
    )
    set_tests_properties(dcp_standalone_e2e_test PROPERTIES TIMEOUT 60)

    dcp_add_gtest(dcp_smoke_test
        SOURCES smoke/SmokeTest.cpp
        INCLUDES ${PROJECT_SOURCE_DIR}/src/common
        LIBS dcp::protocol
    )

    # Algorithm 模块测试（Bellhop 算法）
    add_subdirectory(algorithm/bellhop)
    
    # Common 模块测试
    add_subdirectory(common)
    
    # Master 模块测试（包含 HTTP 服务测试）
    add_subdirectory(master)
    
    # Worker 模块测试
    add_subdirectory(worker)

    # Plugin 模块测试（ModelLoader）
    add_subdirectory(plugins)

    # Standalone 模块测试（单机模式）
    add_subdirectory(standalone)
else()
    message(WARNING "GTest not found. Smoke test target will not be built.")
endif()
