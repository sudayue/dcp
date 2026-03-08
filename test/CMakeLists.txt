# ------------------------
# 测试目标（gtest）
# ------------------------
find_package(GTest QUIET)
if(GTest_FOUND)
    add_executable(dcp_smoke_test
        smoke/SmokeTest.cpp
    )

    # 单测同时依赖：
    # 1) 项目公共头文件（src/common）
    # 2) third_party 头文件（与主工程保持一致）
    target_include_directories(dcp_smoke_test PRIVATE
        ${PROJECT_SOURCE_DIR}/src/common
    )

    target_include_directories(dcp_smoke_test SYSTEM PRIVATE
        ${DCP_THIRD_PARTY_INCLUDE}
    )

    target_link_libraries(dcp_smoke_test PRIVATE dcp_common GTest::gtest GTest::gtest_main)
    add_test(NAME dcp_smoke_test COMMAND dcp_smoke_test)

    # Algorithm 模块测试（Bellhop 算法）
    add_subdirectory(algorithm/bellhop)
    
    # Common 模块测试
    add_subdirectory(common)
    
    # Manager 模块测试（包含 HTTP 服务测试）
    add_subdirectory(manager)
    
    # Worker 模块测试
    add_subdirectory(worker)
else()
    message(WARNING "GTest not found. Smoke test target will not be built.")
endif()
