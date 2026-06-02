# Standalone 模块测试构建配置
# 测试单机模式的完整功能：集成测试、端到端测试、系统测试
# 依赖 bellhop 插件，仅在 bellhop_core 目标可用时构建

if(TARGET bellhop_core)

# ==================== 集成测试 ====================

add_executable(dcp_standalone_integration_test
    integration/StandaloneIntegrationTest.cpp
)

target_include_directories(dcp_standalone_integration_test PRIVATE
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/src/standalone
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/master
    ${PROJECT_SOURCE_DIR}/test/common/integration
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/bellhop-ly-main
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/bellhop-ly-main/include
)

target_link_libraries(dcp_standalone_integration_test PRIVATE
    dcp_standalone_core
    dcp_master_core
    dcp_common
    bellhop_core
    GTest::gtest
    GTest::gtest_main
    
)

add_test(NAME dcp_standalone_integration_test COMMAND dcp_standalone_integration_test)

target_sources(dcp_standalone_integration_test PRIVATE
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/src/BellhopPlugin.cpp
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
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/bellhop-ly-main
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/bellhop-ly-main/include
)

target_link_libraries(dcp_standalone_e2e_test PRIVATE
    dcp_standalone_core
    dcp_master_core
    dcp_common
    bellhop_core
    GTest::gtest
    GTest::gtest_main
    
    dcp::brpc
)

add_test(NAME dcp_standalone_e2e_test COMMAND dcp_standalone_e2e_test)

target_sources(dcp_standalone_e2e_test PRIVATE
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/src/BellhopPlugin.cpp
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
    ${PROJECT_SOURCE_DIR}/test/common/integration
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/bellhop-ly-main
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/bellhop-ly-main/include
)

target_link_libraries(dcp_standalone_system_test PRIVATE
    dcp_standalone_core
    dcp_master_core
    dcp_common
    bellhop_core
    GTest::gtest
    GTest::gtest_main
    
)

add_test(NAME dcp_standalone_system_test COMMAND dcp_standalone_system_test)

target_sources(dcp_standalone_system_test PRIVATE
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/src/BellhopPlugin.cpp
)

# ==================== 测试输出信息 ====================

message(STATUS "Standalone module tests configured:")
  message(STATUS "  - dcp_standalone_integration_test (integration)")
  message(STATUS "  - dcp_standalone_e2e_test (end-to-end)")
  message(STATUS "  - dcp_standalone_system_test (system)")
endif()
