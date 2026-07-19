/**
 * @file SmokeTest.cpp
 * @brief 冒烟测试
 *
 * 验证核心组件可正常工作。
 */

#include <gtest/gtest.h>

#include "operation_status.pb.h"

TEST(SmokeTest, OperationStatusCanRepresentSuccess)
{
    dcp::v1::OperationStatus status;
    status.set_code(dcp::v1::OPERATION_CODE_OK);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, status.code());
}
