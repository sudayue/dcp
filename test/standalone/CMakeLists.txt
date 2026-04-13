# Standalone 模块测试构建配置
# 测试单机模式的完整功能：集成测试、端到端测试、系统测试

# ==================== 集成测试 ====================

add_executable(dcp_standalone_integration_test
    integration/StandaloneIntegrationTest.cpp
)

target_include_directories(dcp_standalone_integration_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/src/standalone
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/master
    ${PROJECT_BINARY_DIR}/src/master
    ${PROJECT_BINARY_DIR}/src/master/proto
    ${PROJECT_SOURCE_DIR}/src/algorithm/bellhop-ly-main
    ${PROJECT_SOURCE_DIR}/src/algorithm/bellhop-ly-main/include
)

target_link_libraries(dcp_standalone_integration_test PRIVATE
    dcp_standalone_core
    dcp_master_core
    dcp_common
    bellhop_core
    GTest::gtest
    GTest::gtest_main
    dcp::gflags
)

add_test(NAME dcp_standalone_integration_test COMMAND dcp_standalone_integration_test)

# 链接 Bellhop 算法注册代码
target_sources(dcp_standalone_integration_test PRIVATE
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/src/BellhopAlgorithm.cpp
)

# ==================== 端到端测试 ====================

add_executable(dcp_standalone_e2e_test
    system/StandaloneEndToEndTest.cpp
)

target_include_directories(dcp_standalone_e2e_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/src/standalone
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/master
    ${PROJECT_BINARY_DIR}/src/master
    ${PROJECT_BINARY_DIR}/src/master/proto
    ${PROJECT_SOURCE_DIR}/src/algorithm/bellhop-ly-main
    ${PROJECT_SOURCE_DIR}/src/algorithm/bellhop-ly-main/include
)

target_link_libraries(dcp_standalone_e2e_test PRIVATE
    dcp_standalone_core
    dcp_master_core
    dcp_common
    bellhop_core
    GTest::gtest
    GTest::gtest_main
    dcp::gflags
    dcp::brpc
)

add_test(NAME dcp_standalone_e2e_test COMMAND dcp_standalone_e2e_test)

# 链接 Bellhop 算法注册代码
target_sources(dcp_standalone_e2e_test PRIVATE
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/src/BellhopAlgorithm.cpp
)

# ==================== 系统测试 ====================

add_executable(dcp_standalone_system_test
    system/StandaloneSystemTest.cpp
)

target_include_directories(dcp_standalone_system_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/src/standalone
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/master
    ${PROJECT_BINARY_DIR}/src/master
    ${PROJECT_BINARY_DIR}/src/master/proto
    ${PROJECT_SOURCE_DIR}/src/algorithm/bellhop-ly-main
    ${PROJECT_SOURCE_DIR}/src/algorithm/bellhop-ly-main/include
)

target_link_libraries(dcp_standalone_system_test PRIVATE
    dcp_standalone_core
    dcp_master_core
    dcp_common
    bellhop_core
    GTest::gtest
    GTest::gtest_main
    dcp::gflags
)

add_test(NAME dcp_standalone_system_test COMMAND dcp_standalone_system_test)

# 链接 Bellhop 算法注册代码
target_sources(dcp_standalone_system_test PRIVATE
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/src/BellhopAlgorithm.cpp
)

# ==================== 测试输出信息 ====================

message(STATUS "Standalone module tests configured:")
message(STATUS "  - dcp_standalone_integration_test (integration)")
message(STATUS "  - dcp_standalone_e2e_test (end-to-end)")
message(STATUS "  - dcp_standalone_system_test (system)")
