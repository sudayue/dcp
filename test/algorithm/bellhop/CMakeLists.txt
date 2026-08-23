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
dcp_add_gtest(dcp_bellhop_interface_test
    SOURCES unit/InterfaceTest.cpp
    INCLUDES ${BELLHOPLY_INCLUDE_DIRS}
    LIBS bellhop_core
)

# ParamsTest - 参数验证单元测试
dcp_add_gtest(dcp_bellhop_params_test
    SOURCES unit/ParamsTest.cpp
    INCLUDES ${BELLHOPLY_INCLUDE_DIRS}
    LIBS bellhop_core
)

# ==================== 集成测试 ====================

# CalculationTest - 完整计算流程测试
dcp_add_gtest(dcp_bellhop_calculation_test
    SOURCES integration/CalculationTest.cpp
    INCLUDES ${BELLHOPLY_INCLUDE_DIRS}
    LIBS bellhop_core
)

# Workaround for GCC 13 internal compiler error with complex templates
target_compile_options(dcp_bellhop_calculation_test PRIVATE
    -fno-tree-ter
)

# ==================== 系统测试 ====================

# EndToEndTest - 端到端测试
dcp_add_gtest(dcp_bellhop_e2e_test
    SOURCES system/EndToEndTest.cpp
    INCLUDES ${BELLHOPLY_INCLUDE_DIRS}
    LIBS bellhop_core
)

# ==================== 测试输出信息 ====================

message(STATUS "BellhopLY tests configured:")
message(STATUS "  - dcp_bellhop_interface_test (unit)")
message(STATUS "  - dcp_bellhop_params_test (unit)")
message(STATUS "  - dcp_bellhop_calculation_test (integration)")
message(STATUS "  - dcp_bellhop_e2e_test (system)")
endif()
