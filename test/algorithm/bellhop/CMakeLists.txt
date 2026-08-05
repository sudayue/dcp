# BellhopLY 测试构建配置
# 依赖: bellhop_core, GTest, ThreadPool
# 仅在 bellhop 插件被构建时可用

if(TARGET bellhop_core)

# Bellhop 测试公共配置
set(BELLHOPLY_INCLUDE_DIRS
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/bellhop-ly-main
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/bellhop-ly-main/include
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/bellhop-ly-main/src/algorithm
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/bellhop-ly-main/src/module
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/bellhop-ly-main/src/util
    ${PROJECT_SOURCE_DIR}/plugins/bellhop/bellhop-ly-main/eigen
)

# ==================== 单元测试 ====================

# InterfaceTest - bhc_interface API 单元测试
add_executable(dcp_bellhop_interface_test
    unit/InterfaceTest.cpp
)

target_include_directories(dcp_bellhop_interface_test PRIVATE
    ${BELLHOPLY_INCLUDE_DIRS}
)


target_link_libraries(dcp_bellhop_interface_test PRIVATE
    bellhop_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_bellhop_interface_test COMMAND dcp_bellhop_interface_test)
dcp_label_test(dcp_bellhop_interface_test bellhop unit)

# ParamsTest - 参数验证单元测试
add_executable(dcp_bellhop_params_test
    unit/ParamsTest.cpp
)

target_include_directories(dcp_bellhop_params_test PRIVATE
    ${BELLHOPLY_INCLUDE_DIRS}
)


target_link_libraries(dcp_bellhop_params_test PRIVATE
    bellhop_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_bellhop_params_test COMMAND dcp_bellhop_params_test)
dcp_label_test(dcp_bellhop_params_test bellhop unit)

# ==================== 集成测试 ====================

# CalculationTest - 完整计算流程测试
add_executable(dcp_bellhop_calculation_test
    integration/CalculationTest.cpp
)

# Workaround for GCC 13 internal compiler error with complex templates
target_compile_options(dcp_bellhop_calculation_test PRIVATE
    -fno-tree-ter
)

target_include_directories(dcp_bellhop_calculation_test PRIVATE
    ${BELLHOPLY_INCLUDE_DIRS}
)


target_link_libraries(dcp_bellhop_calculation_test PRIVATE
    bellhop_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_bellhop_calculation_test COMMAND dcp_bellhop_calculation_test)
dcp_label_test(dcp_bellhop_calculation_test bellhop integration)

# ==================== 系统测试 ====================

# EndToEndTest - 端到端测试
add_executable(dcp_bellhop_e2e_test
    system/EndToEndTest.cpp
)

target_include_directories(dcp_bellhop_e2e_test PRIVATE
    ${BELLHOPLY_INCLUDE_DIRS}
)


target_link_libraries(dcp_bellhop_e2e_test PRIVATE
    bellhop_core
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME dcp_bellhop_e2e_test COMMAND dcp_bellhop_e2e_test)
dcp_label_test(dcp_bellhop_e2e_test bellhop system)

# ==================== 测试输出信息 ====================

message(STATUS "BellhopLY tests configured:")
  message(STATUS "  - dcp_bellhop_interface_test (unit)")
  message(STATUS "  - dcp_bellhop_params_test (unit)")
  message(STATUS "  - dcp_bellhop_calculation_test (integration)")
  message(STATUS "  - dcp_bellhop_e2e_test (system)")
endif()
