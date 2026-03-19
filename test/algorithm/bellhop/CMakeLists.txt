# BellhopLY 测试构建配置
# 依赖: bellhop_core, GTest, ThreadPool

# Bellhop 测试公共配置
set(BELLHOPLY_INCLUDE_DIRS
    ${PROJECT_SOURCE_DIR}/src/algorithm/bellhop-ly-main/include
    ${PROJECT_SOURCE_DIR}/src/algorithm/bellhop-ly-main/src/algorithm
    ${PROJECT_SOURCE_DIR}/src/algorithm/bellhop-ly-main/src/module
    ${PROJECT_SOURCE_DIR}/src/algorithm/bellhop-ly-main/src/util
    ${PROJECT_SOURCE_DIR}/src/algorithm/bellhop-ly-main/eigen
)

# ==================== 单元测试 ====================

# InterfaceTest - bhc_interface API 单元测试
add_executable(dcp_bellhop_interface_test
    unit/InterfaceTest.cpp
)

target_include_directories(dcp_bellhop_interface_test PRIVATE
    ${BELLHOPLY_INCLUDE_DIRS}
)

target_include_directories(dcp_bellhop_interface_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_bellhop_interface_test PRIVATE
    bellhop_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_bellhop_interface_test COMMAND dcp_bellhop_interface_test)

# ParamsTest - 参数验证单元测试
add_executable(dcp_bellhop_params_test
    unit/ParamsTest.cpp
)

target_include_directories(dcp_bellhop_params_test PRIVATE
    ${BELLHOPLY_INCLUDE_DIRS}
)

target_include_directories(dcp_bellhop_params_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_bellhop_params_test PRIVATE
    bellhop_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_bellhop_params_test COMMAND dcp_bellhop_params_test)

# ==================== 集成测试 ====================

# CalculationTest - 完整计算流程测试
add_executable(dcp_bellhop_calculation_test
    integration/CalculationTest.cpp
)

target_include_directories(dcp_bellhop_calculation_test PRIVATE
    ${BELLHOPLY_INCLUDE_DIRS}
)

target_include_directories(dcp_bellhop_calculation_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_bellhop_calculation_test PRIVATE
    bellhop_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_bellhop_calculation_test COMMAND dcp_bellhop_calculation_test)

# ShardMergeEquivalenceTest - 分片聚合等价性集成测试
add_executable(dcp_bellhop_shard_merge_equiv_test
    integration/ShardMergeEquivalenceTest.cpp
)

target_include_directories(dcp_bellhop_shard_merge_equiv_test PRIVATE
    ${BELLHOPLY_INCLUDE_DIRS}
    ${PROJECT_SOURCE_DIR}/src/common
    ${PROJECT_SOURCE_DIR}/src/master
)

target_include_directories(dcp_bellhop_shard_merge_equiv_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_bellhop_shard_merge_equiv_test PRIVATE
    bellhop_core
    dcp_common
    dcp_master_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_bellhop_shard_merge_equiv_test COMMAND dcp_bellhop_shard_merge_equiv_test)

# ==================== 系统测试 ====================

# EndToEndTest - 端到端测试
add_executable(dcp_bellhop_e2e_test
    system/EndToEndTest.cpp
)

target_include_directories(dcp_bellhop_e2e_test PRIVATE
    ${BELLHOPLY_INCLUDE_DIRS}
)

target_include_directories(dcp_bellhop_e2e_test SYSTEM PRIVATE
    ${DCP_THIRD_PARTY_INCLUDE}
)

target_link_libraries(dcp_bellhop_e2e_test PRIVATE
    bellhop_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_bellhop_e2e_test COMMAND dcp_bellhop_e2e_test)

# ==================== 测试输出信息 ====================

message(STATUS "BellhopLY tests configured:")
message(STATUS "  - dcp_bellhop_interface_test (unit)")
message(STATUS "  - dcp_bellhop_params_test (unit)")
message(STATUS "  - dcp_bellhop_calculation_test (integration)")
message(STATUS "  - dcp_bellhop_shard_merge_equiv_test (integration)")
message(STATUS "  - dcp_bellhop_e2e_test (system)")
